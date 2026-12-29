#pragma once

// Colour vision on the showcase's card (docs/VISUAL_SYSTEM.md §13). Every state a control shows -
// a knob's, a slider's and a meter's value, a switch on or off, the selected tab, the focus, a
// menu's highlighted row and its checked choice - is drawn twice, once in each of two states, and
// the two pictures are compared pixel by pixel as typical eyes and each of the three dichromacies
// see them. A state reads when enough of what changes changes by 3:1, WCAG 2's figure for a state
// shown by more than hue. Development only.

#include <keel/ui/core/theme.hpp>
#include <keel/ui/widgets/visual_systems.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace keel::showcase {

/// One card to check: a system's, or a theme's on a concept's own ground.
struct Subject {
    std::string name;
    const ui::Theme* theme = nullptr;
    std::optional<ui::visual::System> system;
};

/// Checks every state of every subject's card as each colour vision sees it, and writes into `out`
/// colour-vision.md (each state's figures for each kind of eyes) and, for each subject, a sheet of
/// its card as each sees it. True when every state reads for every kind of eyes.
bool checkColourVision(const std::vector<Subject>& subjects, const std::filesystem::path& out, float scale);

} // namespace keel::showcase
