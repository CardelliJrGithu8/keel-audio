#pragma once
#include <keel/ui/core/scene.hpp>
#include <keel/ui/core/visual_design.hpp>
#include <keel/ui/widgets/controls.hpp>
namespace showcase {
keel::ui::Panel& card(keel::ui::Element& parent, const keel::ui::visual::Design& design, const char* title,
                      keel::ui::Rect bounds);
void atlas(keel::ui::Scene& scene);
bool render(keel::ui::Scene& scene, const char* path, float scale);
} // namespace showcase
