#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/ui/core/element.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/core/theme.hpp>
#include <keel/ui/widgets/dropdown.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// A product's choice of appearance (docs/VISUAL_SYSTEM.md §11). The product offers whole themes -
// its own look over Keel's dark and light, a visual system, a high-contrast variant - and the
// person chooses one. The choice is the person's, not the music's: it is kept per person and per
// product beside the product's presets, never in a preset or in the plug-in's state, and every
// open editor of the product takes it up at once. While the person's system asks for high contrast,
// the product's high-contrast choice is on, and a choice made then is kept for those times alone
// (§15). Threads: Control (UI thread).

namespace keel::ui {

class Appearance {
public:
    struct Choice {
        std::string id;   ///< what is kept: stable across versions, never shown
        std::string name; ///< what the person reads in the picker
        Theme theme;      ///< whole: Keel's tokens and the product's own
        /// For someone who needs more contrast than the others give: on while the person's system
        /// asks for high contrast (followSystem). A product marks one choice, or none.
        bool highContrast = false;
    };
    /// An observer's token, for removeObserver.
    using Observer = std::uint64_t;

    /// The chosen theme goes on `scene`, which must outlive this.
    explicit Appearance(Scene& scene);
    ~Appearance();
    Appearance(const Appearance&) = delete;
    Appearance& operator=(const Appearance&) = delete;

    /// What the product offers, its default first, and puts on the scene the one the person kept
    /// (remember), or the default. The product calls it at the top of Editor::build(), so its tree is
    /// built in that theme. Offering again replaces the list, keeping the choice where its id is
    /// still offered.
    void offer(std::vector<Choice> choices);
    [[nodiscard]] const std::vector<Choice>& choices() const noexcept { return choices_; }
    /// The index of the choice on the scene; 0 when nothing is offered.
    [[nodiscard]] std::size_t current() const noexcept { return current_; }

    /// The person's choice: on this scene at once, kept for next time when a file is remembered,
    /// and taken up by every other open appearance that remembers the same file and offers the same
    /// id. Made while the system's high contrast is followed, it is kept for those times alone, and
    /// the person's other choice comes back when the system stops asking. An index out of range, or
    /// an id not offered, changes nothing (false).
    bool choose(std::size_t index);
    bool choose(std::string_view id);
    void setExplicitDefaults(bool enabled) noexcept;
    [[nodiscard]] bool explicitDefaults() const noexcept;
    [[nodiscard]] base::Status saveCurrentAsDefault(const base::NonRealtime& nrt);

    /// Keeps the choice in `file` from now on, and puts on the scene the choice the file keeps, if
    /// it is offered. The side that opens an editor for a person calls it - the plug-in adapters and
    /// the standalone shell, through Editor::rememberAppearance - and nothing else does, so an
    /// editor built by a test never reads what a person chose. An unreadable or foreign file is
    /// left alone until the person chooses.
    void remember(const base::NonRealtime& nrt, std::string file);
    /// The file the choice is kept in; empty when it is kept for this session only.
    [[nodiscard]] const std::string& file() const noexcept { return file_; }

    /// What the person's system asks (Scene::systemPreferences). While it asks for high contrast and
    /// the product marks a choice `highContrast`, that choice is on, or the one the person chose at
    /// such a time; when it stops asking, the person's other choice comes back. A product that marks
    /// none is unaffected. An Editor tells its appearance whenever its scene hears; an appearance
    /// used alone is told by whoever holds it.
    void followSystem(const SystemPreferences& preferences);
    /// Whether the system's high contrast is followed now: asked for, and a choice marked for it.
    [[nodiscard]] bool followingHighContrast() const noexcept;

    /// For a test of what must hold in every appearance - a PresetBar never folded to Hidden
    /// (PresetBar::fold), words inside their rows: puts each choice on the scene in turn, lays the
    /// scene out at `size`, and calls `visit` with it. Nothing is kept: no file is written and no other
    /// editor follows. Afterwards the choice that was on, and the scene's size, are put back.
    void walk(Size size, const std::function<void(const Choice&)>& visit);

    /// Called after the choice changed, from here, from another editor of the product or because
    /// the system's high contrast began or ended.
    Observer addObserver(std::function<void()> callback);
    void removeObserver(Observer token) noexcept;

private:
    /// Puts choice `index` on the scene and tells the observers.
    void apply(std::size_t index);
    /// The choice the person keeps for the times the system asks for high contrast, or for the
    /// others, as an index: the id kept for those times if it is offered, else the product's
    /// high-contrast choice (`contrast`) or its default.
    [[nodiscard]] std::size_t keptChoice(bool contrast) const noexcept;
    /// Another editor's choice: kept in the slot it was made for, and put on if this one is in
    /// that slot too.
    void take(bool contrast, const std::string& id);
    void store(const base::NonRealtime& nrt, bool contrast) const;

    Scene* scene_;
    std::vector<Choice> choices_;
    std::size_t current_ = 0;
    std::string file_;
    std::string kept_;         ///< the id chosen or kept for when the system asks nothing
    std::string keptContrast_; ///< the id chosen or kept for when it asks for high contrast
    bool explicitDefaults_ = false;
    bool asked_ = false;       ///< the system asks for high contrast
    std::vector<std::pair<Observer, std::function<void()>>> observers_;
    Observer nextObserver_ = 1;
};

/// Where a product keeps the person's interface choices: <per-user data directory>/<vendor>/
/// <product>/Interface.json, beside its Presets folder and its Standalone.json, the names made safe
/// for a path the same way. Empty without a data directory.
[[nodiscard]] std::string interfacePreferencesFileFor(std::string_view vendor, std::string_view product);

/// Every one of Keel's visual systems as a person's choice (docs/VISUAL_SYSTEM.md §16), for
/// Appearance::offer. `own`, the product's own look, comes first and is the default. Then the
/// seventeen designed systems, Bright Studio to Surreal (keel/ui/widgets/visual_systems.hpp), each
/// kept by its system id ("toy", "brut") and named as the system is, each standing on its scenery
/// wherever the product marks its root panel as the ground (Panel::setGround). Last comes "High
/// contrast": the product's own look made so (visual::highContrast), marked for the times the
/// person's system asks for high contrast. Keel's dark theme as it was (System::Classic) is not
/// offered: the product's own look stands in its place.
///
/// Each system's theme also holds every token of `own`'s that Keel does not know by name
/// (visual::isKeelToken, Theme::fillFrom), so that what a product paints with tokens of its own - a
/// section's tint, a display's colours, a look it registered for one control - still finds them.
/// Those tokens keep the product's colours in every system; a product that wants them to follow
/// each system sets them on the choices returned, before it offers them. Keel's own tokens - a
/// look's inks, parts and metrics, the meter's colours - stay the system's, even those the system
/// leaves to a fallback: a product's tuned well or key face would put its words on the wrong ground
/// in a system that does not set them. A product that wants one of them in every system sets it on
/// the choices returned in the same way.
[[nodiscard]] std::vector<Appearance::Choice> visualSystemChoices(Appearance::Choice own);

/// The choice, as a person makes it: a dropdown of what the appearance offers, showing the current
/// one, and following a choice made anywhere else. Hidden while fewer than two are offered. An
/// empty title shows none, and the dropdown still names itself "Appearance" to a screen reader.
class AppearancePicker final : public Element {
public:
    explicit AppearancePicker(Appearance& appearance, std::string_view title = "Appearance");
    ~AppearancePicker() override;
    AppearancePicker(const AppearancePicker&) = delete;
    AppearancePicker& operator=(const AppearancePicker&) = delete;

    /// Re-reads the appearance: its choices and which is on.
    void refresh();
    [[nodiscard]] Dropdown& dropdown() noexcept { return *dropdown_; }
    [[nodiscard]] std::string_view typeName() const noexcept override { return "AppearancePicker"; }

private:
    Appearance* appearance_;
    Appearance::Observer observer_ = 0;
    Dropdown* dropdown_;
};

} // namespace keel::ui
