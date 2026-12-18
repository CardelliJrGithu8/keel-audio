#pragma once

// The theme explorer (docs/VISUAL_SYSTEM.md §12): a theme edited live on the showcase's card, and
// exported. It starts from any of the eighteen systems, a generated concept or a theme file. Any
// part, ink, colour, proportion or type role of the parametric look can be changed, each change on
// the card at once and undoable. The look's readability is measured as it changes, against a rule
// chosen, and can be made to meet it; the card can show the theme made high-contrast. What it makes
// is saved as a whole theme, as only the changes from where it started, or copied as code that
// builds it. Development only: it has no audio and ships nothing.

#include <keel/ui/widgets/visual_systems.hpp>

#include <filesystem>
#include <optional>

namespace keel::showcase {

/// The explorer in a window: started from `system` (Bright Studio when none), with `file`, when one
/// is given, opened onto it and followed whenever it is saved.
int explore(std::optional<ui::visual::System> system, const std::filesystem::path& file);

/// The explorer built without a window and driven through its own controls, as a person or a
/// screen reader would drive it. Each step's result is checked and printed, and its renders and
/// exports are written to `directory`. Non-zero when a step fails.
int exploreCheck(const std::filesystem::path& directory);

} // namespace keel::showcase
