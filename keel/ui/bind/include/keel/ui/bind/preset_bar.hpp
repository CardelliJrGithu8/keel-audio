#pragma once

#include <keel/base/roles.hpp>
#include <keel/params/value_store.hpp>
#include <keel/presets/library.hpp>
#include <keel/processor/history.hpp>
#include <keel/processor/instance.hpp>
#include <keel/ui/bind/preset_browser.hpp>
#include <keel/ui/core/element.hpp>
#include <keel/ui/core/files.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/menu.hpp>
#include <keel/ui/widgets/popup.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The preset bar (docs/PRESETS.md §4): previous / name / next / Browse / Save, then KEEP, EXPORT BANK
// and IMPORT BANK, over a presets::Library the bar owns for the editor's instance. The buttons drive
// the library, the label shows the current preset with a trailing asterisk while a person's edits are
// unsaved (Library::modified; the host's automation does not mark it, docs/PRESETS.md §4), Browse
// drops the preset browser (the list with load, save as, rename and delete) below
// the bar, KEEP saves the sound playing as a new preset in Favourites, and the bank buttons write
// every user preset into one file and read one back (keel/presets/bank.hpp). The bar refreshes
// itself on its own actions, on the library's changes and on every parameter change it hears from
// the instance's value store.
//
// The owner's order, 2026-10-02: Browse beside the preset it browses, Save after it, and the three
// High Wired Nerves had to themselves in every product's bar. Given less room than all of that, the
// bar folds (Fold): KEEP and the bank buttons into one "..." menu, then that menu too, leaving the
// five preset buttons. What it asks its parent for is a fold's room, the same whatever fold it is in,
// so the fold never feeds back into its own size: by default the preset buttons and the menu, so that
// an editor at its preferred size has every action in reach; a product may ask for every button. It
// takes a row's spare room before anything beside it, up to every button's, and gives up room before
// anything beside it, so a title is never clipped in its place. Threads: Control (UI thread).

namespace keel::ui {

class PresetBar final : public Element, private params::Listener {
public:
    /// How the bar fits the room its parent gives it.
    enum class Fold : std::uint8_t {
        None,   ///< every button
        Menu,   ///< KEEP, EXPORT BANK and IMPORT BANK as the items of one "..." menu
        Hidden, ///< the preset buttons alone: what the bar was before 2026-10-02
    };

    /// What KEEP calls a kept sound and how it tags it; the first tag is its category.
    struct Keeping {
        std::string name;
        std::vector<std::string> tags;
    };

    /// The tag KEEP files kept sounds under.
    static constexpr std::string_view kFavourites = "Favourites";
    /// Between the preset buttons, and before each of the three that follow them.
    static constexpr float kGap = 6.0f;
    static constexpr float kGroupGap = 14.0f;
    /// The bar's weights against an ordinary item's 1: it takes a row's spare room first, up to the
    /// room of every button, and gives up room first when the row is short.
    static constexpr float kGrow = 1000.0f;
    static constexpr float kShrink = 1000.0f;

    PresetBar(processor::Instance& instance, presets::Library::Config config);
    ~PresetBar() override;

    /// Rewrites the label from the library's state.
    void refresh();
    /// The history the browser's preset loads record themselves in (docs/UNDO.md); the bar hands
    /// it to the browser it opens.
    void setHistory(processor::History* history) noexcept;
    [[nodiscard]] presets::Library& library() noexcept { return library_; }
    [[nodiscard]] Button& previousButton() noexcept { return *previous_; }
    [[nodiscard]] Button& nextButton() noexcept { return *next_; }
    [[nodiscard]] Button& browseButton() noexcept { return *browse_; }
    [[nodiscard]] Button& saveButton() noexcept { return *save_; }
    [[nodiscard]] Button& keepButton() noexcept { return *keep_; }
    [[nodiscard]] Button& exportBankButton() noexcept { return *exportBank_; }
    [[nodiscard]] Button& importBankButton() noexcept { return *importBank_; }
    /// "...": shown in place of the three while the bar is folded into a menu.
    [[nodiscard]] Button& moreButton() noexcept { return *more_; }
    /// The current name also opens the preset bank by click, Enter, Space or accessibility Invoke.
    [[nodiscard]] Label& nameLabel() noexcept { return *name_; }

    /// Shows the browser (created under the scene's root on first use) dropped below the bar,
    /// with its list focused. Nothing happens while the bar is not in a scene.
    void openBrowser();
    void closeBrowser();
    [[nodiscard]] bool browserOpen() const noexcept;
    /// The browser once it exists (null before the first openBrowser()); the scene root owns it.
    [[nodiscard]] PresetBrowser* browser() const noexcept { return browser_; }

    /// KEEP: saves the sound playing as a new user preset tagged Favourites, never over another
    /// file. While the sound is still the current favourite's, as the library last loaded or kept it
    /// (presets::Library::matchesCurrent), it says the preset is kept already and writes nothing;
    /// once anything a preset holds has moved - by a person, the host's automation, the model - it
    /// keeps the new sound. Returns whether a preset was written.
    bool keep();
    /// EXPORT BANK: asks the platform where to write every user preset as one bank.
    void exportBank();
    /// IMPORT BANK: asks the platform for a bank and adds its presets to the user's.
    void importBank();

    /// Names and tags what KEEP keeps, asked at each press. Without it a kept sound is named after
    /// the preset it started from - numbered until no preset of the library has the name - or
    /// "Kept sound" without one, and tagged Favourites and that preset's category.
    void setKeeping(std::function<Keeping()> keeping) { keeping_ = std::move(keeping); }
    /// Where the bar's messages go: what KEEP and the bank buttons did, or why they could not. A
    /// product with a status line of its own sends them there. Without one the bar opens the
    /// browser with the message in its status line, except for a kept sound, which the label
    /// shows by its name.
    void setOnReport(std::function<void(std::string_view)> report) { onReport_ = std::move(report); }

    [[nodiscard]] Fold fold() const noexcept { return fold_; }
    /// The fold whose room the bar asks its parent for. Fold::Menu by default, so that an editor laid
    /// out at its preferred size has every action in reach, at most 53 dip more than the bar asked
    /// before 2026-10-02 (Fold::Hidden). Fold::None asks for every button, for an editor that sizes
    /// itself to show them all, as Keel's template does.
    void setPreferredFold(Fold fold);
    [[nodiscard]] Fold preferredFold() const noexcept { return preferredFold_; }
    /// The menu "..." opens, once it has been opened (null before); the scene root owns it.
    [[nodiscard]] Menu* moreMenu() const noexcept { return moreMenu_; }
    void openMore();
    void closeMore();
    [[nodiscard]] bool moreOpen() const noexcept;

    /// The room of the preferred fold, whatever the fold; the maximum width is every button's.
    Size measure(const BoxConstraints& constraints) override;
    void layoutChildren() override;
    void onDetached() override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "PresetBar"; }

private:
    void parameterChanged(std::uint32_t param, float plain, params::EditSource source) override;

    /// The main-axis room the children `fold` shows take, gaps and margins included.
    [[nodiscard]] float rowWidth(Fold fold);
    /// Shows the children `fold` shows and hides the rest.
    void applyFold(Fold fold);
    [[nodiscard]] Keeping defaultKeeping() const;
    /// Sends a message to the product, or shows it in the browser unless `quiet`.
    void report(std::string_view text, bool quiet = false);
    [[nodiscard]] std::vector<FileFilter> bankFilters() const;

    processor::Instance* instance_;
    base::NonRealtime nrt_; ///< the library's file I/O runs on the UI thread
    presets::Library library_;
    Button* previous_;
    Label* name_;
    Button* next_;
    Button* browse_;
    Button* save_;
    Button* keep_;
    Button* exportBank_;
    Button* importBank_;
    Button* more_;
    PresetBrowser* browser_ = nullptr;
    bool browserReturnToName_ = false;
    Popup* morePopup_ = nullptr;
    Menu* moreMenu_ = nullptr;
    processor::History* history_ = nullptr;
    std::function<Keeping()> keeping_;
    std::function<void(std::string_view)> onReport_;
    Fold fold_ = Fold::None;
    Fold preferredFold_ = Fold::Menu;
    std::optional<float> autoMaxWidth_; ///< the maximum width the bar set itself, so a product's own is kept
    std::string shown_;
};

} // namespace keel::ui
