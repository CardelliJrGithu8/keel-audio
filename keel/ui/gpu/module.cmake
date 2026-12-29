keel_add_module(ui/gpu DEPENDS base image ui/paint ui/text WINDOWS_LIBS d3d11 dxgi)

# Shaders are compiled at build time into byte arrays; the renderer never compiles HLSL at run
# time (docs/UI_DESIGN.md §4). fxc ships with every Windows SDK and is on the PATH inside the
# Visual Studio developer environment (scripts/win-env.cmd).
if(WIN32)
  find_program(KEEL_FXC fxc)
  if(NOT KEEL_FXC)
    message(FATAL_ERROR "keel/ui/gpu: fxc.exe (Windows SDK HLSL compiler) not found on the PATH; run CMake inside the Visual Studio developer environment or set KEEL_FXC")
  endif()
  set(_shader_dir "${KEEL_ROOT}/keel/ui/gpu/shaders")
  set(_shader_out "${CMAKE_BINARY_DIR}/generated/keel/ui/gpu")
  file(MAKE_DIRECTORY "${_shader_out}")
  add_custom_command(
    OUTPUT "${_shader_out}/ui_vs.h"
    COMMAND "${KEEL_FXC}" /nologo /T vs_5_0 /E VsMain /O3 /Fh "${_shader_out}/ui_vs.h" /Vn kUiVertexShader "${_shader_dir}/ui.hlsl"
    DEPENDS "${_shader_dir}/ui.hlsl"
    COMMENT "Compiling ui.hlsl (vertex)"
    VERBATIM)
  add_custom_command(
    OUTPUT "${_shader_out}/ui_ps.h"
    COMMAND "${KEEL_FXC}" /nologo /T ps_5_0 /E PsMain /O3 /Fh "${_shader_out}/ui_ps.h" /Vn kUiPixelShader "${_shader_dir}/ui.hlsl"
    DEPENDS "${_shader_dir}/ui.hlsl"
    COMMENT "Compiling ui.hlsl (pixel)"
    VERBATIM)
  # The offscreen passes of layer effects and backdrops (docs/VISUAL_SYSTEM.md §3).
  foreach(_pass IN ITEMS "vs_5_0;VsFullscreen;effects_vs;kEffectsVertexShader"
                         "ps_5_0;PsDownsample;effects_downsample_ps;kEffectsDownsampleShader"
                         "ps_5_0;PsBlur;effects_blur_ps;kEffectsBlurShader")
    list(GET _pass 0 _profile)
    list(GET _pass 1 _entry)
    list(GET _pass 2 _header)
    list(GET _pass 3 _symbol)
    add_custom_command(
      OUTPUT "${_shader_out}/${_header}.h"
      COMMAND "${KEEL_FXC}" /nologo /T ${_profile} /E ${_entry} /O3 /Fh "${_shader_out}/${_header}.h" /Vn ${_symbol} "${_shader_dir}/effects.hlsl"
      DEPENDS "${_shader_dir}/effects.hlsl"
      COMMENT "Compiling effects.hlsl (${_entry})"
      VERBATIM)
    target_sources(keel_ui_gpu PRIVATE "${_shader_out}/${_header}.h")
  endforeach()
  target_sources(keel_ui_gpu PRIVATE "${_shader_out}/ui_vs.h" "${_shader_out}/ui_ps.h" "${_shader_dir}/ui.hlsl" "${_shader_dir}/effects.hlsl")
  target_include_directories(keel_ui_gpu PRIVATE "${CMAKE_BINARY_DIR}/generated")
  set_source_files_properties("${_shader_dir}/ui.hlsl" "${_shader_dir}/effects.hlsl" PROPERTIES HEADER_FILE_ONLY TRUE)
endif()

if(TARGET keel_ui_gpu_tests)
  target_include_directories(keel_ui_gpu_tests PRIVATE "${KEEL_ROOT}/keel/ui/gpu/src")
  target_compile_definitions(keel_ui_gpu_tests PRIVATE "KEEL_UI_GPU_TEST_DIR=\"${KEEL_ROOT}/keel/ui/gpu/tests\"")
endif()
