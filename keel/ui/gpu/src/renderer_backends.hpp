#pragma once

#include <keel/ui/gpu/renderer.hpp>

// Backend factories, one per platform source directory. Selected by Renderer::create.

namespace keel::ui::gpu {

#if KEEL_OS_WINDOWS
[[nodiscard]] base::Result<std::unique_ptr<Renderer>> createD3D11Renderer(const RendererOptions& options);
#endif

} // namespace keel::ui::gpu
