#pragma once

#include <keel/ui/core/element.hpp>

// The flex layout used by Element's defaults (docs/UI_DESIGN.md §9): a single-line flex model
// with grow, shrink, basis, gaps, padding, margins, justification, alignment and absolute
// children. Exposed for custom containers and tests. Threads: Control (UI thread).

namespace keel::ui::layout {

/// The content size of `container` when its children are laid out by the flex model, before
/// the container's own fixed and min/max sizes apply.
[[nodiscard]] Size measureFlex(Element& container, const BoxConstraints& constraints);

/// Positions the children of `container` inside its content box.
void layoutFlex(Element& container);

/// Applies an element's fixed and min/max sizes and the constraints to a measured size.
[[nodiscard]] Size applySizeStyle(const LayoutStyle& style, Size measured, const BoxConstraints& constraints) noexcept;

} // namespace keel::ui::layout
