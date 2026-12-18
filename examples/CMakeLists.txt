# Example products (Ring 7, docs/ARCHITECTURE.md §4). Each example is a small library linked by
# the tools that host it and by its own verification tests and benchmarks.

add_library(keel_example_reference_chain STATIC
  reference_chain/src/reference_chain.cpp
  reference_chain/include/keel/examples/reference_chain.hpp)
add_library(keel::example_reference_chain ALIAS keel_example_reference_chain)
target_include_directories(keel_example_reference_chain PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/reference_chain/include")
target_link_libraries(keel_example_reference_chain
  PUBLIC keel::processor keel::params keel::dsp keel::audio keel::base
  PRIVATE keel::render keel::state)
keel_target_defaults(keel_example_reference_chain)
keel_register_render_model(keel::example_reference_chain
  HEADER keel/examples/reference_chain.hpp FUNCTION keel::examples::registerReferenceChain)

if(KEEL_BUILD_TESTS)
  keel_add_test(keel_reference_chain_tests
    SOURCES reference_chain/tests/reference_chain_test.cpp
    DEPENDS keel::example_reference_chain keel::render keel::processor keel::dsp keel::rt)
endif()

if(TARGET keel::bench)
  keel_add_bench(keel_reference_chain_bench
    SOURCES reference_chain/bench/reference_chain_bench.cpp
    DEPENDS keel::example_reference_chain keel::processor keel::rt)
endif()

# The polyphonic synthesizer (M9): the voice pool and the modulation matrix in a product.
add_library(keel_example_poly_synth STATIC
  poly_synth/src/poly_synth.cpp
  poly_synth/src/voice_kernels.cpp
  poly_synth/include/keel/examples/poly_synth.hpp
  poly_synth/include/keel/examples/detail/voice_kernels.hpp)
add_library(keel::example_poly_synth ALIAS keel_example_poly_synth)
target_include_directories(keel_example_poly_synth PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/poly_synth/include")
target_link_libraries(keel_example_poly_synth
  PUBLIC keel::processor keel::params keel::mod keel::voices keel::presets keel::dsp keel::simd keel::events keel::audio keel::base
  PRIVATE keel::render keel::state)
keel_target_defaults(keel_example_poly_synth)
keel_register_render_model(keel::example_poly_synth
  HEADER keel/examples/poly_synth.hpp FUNCTION keel::examples::registerPolySynth)
# The voice batch kernels (eight voices per lane set, M28) are compiled once per instruction-set target
# (docs/adr/0004); the scalar per-voice loop stays the reference edition.
keel_add_simd_kernels(keel_example_poly_synth
  SOURCES poly_synth/src/kernels/voice_kernels.cpp
  DEPENDS keel::base keel::simd keel::dsp)
# The factory presets (poly_synth/presets) as a `keel embed` table: PolySynth::factoryPresets().
keel_embed_resources(keel_example_poly_synth NAME poly_synth_presets
  FILES poly_synth/presets/Init.keelpreset poly_synth/presets/Pad.keelpreset poly_synth/presets/Pluck.keelpreset)

if(KEEL_BUILD_TESTS)
  keel_add_test(keel_poly_synth_tests
    SOURCES poly_synth/tests/poly_synth_test.cpp
    DEPENDS keel::example_poly_synth keel::render keel::processor keel::mod keel::voices keel::rt)
endif()

if(TARGET keel::bench)
  keel_add_bench(keel_poly_synth_bench
    SOURCES poly_synth/bench/poly_synth_bench.cpp
    DEPENDS keel::example_poly_synth keel::processor keel::rt)
endif()

# The spectral freeze (M12): the STFT engine and the phase vocoder in an effect.
add_library(keel_example_spectral_freeze STATIC
  spectral_freeze/src/spectral_freeze.cpp
  spectral_freeze/include/keel/examples/spectral_freeze.hpp)
add_library(keel::example_spectral_freeze ALIAS keel_example_spectral_freeze)
target_include_directories(keel_example_spectral_freeze PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/spectral_freeze/include")
target_link_libraries(keel_example_spectral_freeze
  PUBLIC keel::processor keel::params keel::spectral keel::dsp keel::audio keel::base
  PRIVATE keel::render keel::state)
keel_target_defaults(keel_example_spectral_freeze)
keel_register_render_model(keel::example_spectral_freeze
  HEADER keel/examples/spectral_freeze.hpp FUNCTION keel::examples::registerSpectralFreeze)

if(KEEL_BUILD_TESTS)
  keel_add_test(keel_spectral_freeze_tests
    SOURCES spectral_freeze/tests/spectral_freeze_test.cpp
    DEPENDS keel::example_spectral_freeze keel::render keel::processor keel::spectral keel::dsp keel::rt)
endif()

if(TARGET keel::bench)
  keel_add_bench(keel_spectral_freeze_bench
    SOURCES spectral_freeze/bench/spectral_freeze_bench.cpp
    DEPENDS keel::example_spectral_freeze keel::processor keel::rt)
endif()

# The granular sketch (M12): the grain engine granulating its live input.
add_library(keel_example_granular_sketch STATIC
  granular_sketch/src/granular_sketch.cpp
  granular_sketch/include/keel/examples/granular_sketch.hpp)
add_library(keel::example_granular_sketch ALIAS keel_example_granular_sketch)
target_include_directories(keel_example_granular_sketch PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/granular_sketch/include")
target_link_libraries(keel_example_granular_sketch
  PUBLIC keel::processor keel::params keel::grains keel::dsp keel::audio keel::rt keel::base
  PRIVATE keel::render keel::state)
keel_target_defaults(keel_example_granular_sketch)
keel_register_render_model(keel::example_granular_sketch
  HEADER keel/examples/granular_sketch.hpp FUNCTION keel::examples::registerGranularSketch)

if(KEEL_BUILD_TESTS)
  keel_add_test(keel_granular_sketch_tests
    SOURCES granular_sketch/tests/granular_sketch_test.cpp
    DEPENDS keel::example_granular_sketch keel::render keel::processor keel::grains keel::dsp keel::rt)
endif()

if(TARGET keel::bench)
  keel_add_bench(keel_granular_sketch_bench
    SOURCES granular_sketch/bench/granular_sketch_bench.cpp
    DEPENDS keel::example_granular_sketch keel::processor keel::rt)
endif()

# The curve shaper (examples/curve_shaper) is an installed-SDK consumer that scripts/sdk_smoke.py
# builds from outside the tree. Its experimental oversampled composition, shaping_path.hpp, is
# tested here, so that no framework test target includes example code.
if(KEEL_BUILD_TESTS)
  keel_add_test(keel_curve_shaper_tests
    SOURCES curve_shaper/tests/shaping_path_test.cpp curve_shaper/tests/shaping_quality_test.cpp
    DEPENDS keel::dsp keel::rt)
endif()

if(KEEL_BUILD_UI)
  # The chain's editor: product UI code on top of the widget and binding modules.
  add_library(keel_example_reference_chain_editor STATIC
    reference_chain/src/reference_chain_editor.cpp
    reference_chain/include/keel/examples/reference_chain_editor.hpp)
  add_library(keel::example_reference_chain_editor ALIAS keel_example_reference_chain_editor)
  target_link_libraries(keel_example_reference_chain_editor
    PUBLIC keel::example_reference_chain keel::ui_bind keel::ui_widgets keel::ui_core keel::ui_text keel::ui_paint keel::processor keel::params keel::base)
  keel_target_defaults(keel_example_reference_chain_editor)

  # The poly synth's editor (M16): knobs per parameter group, the preset bar over the embedded
  # factory presets (poly_synth/presets, a `keel embed` table) and the output meter.
  add_library(keel_example_poly_synth_editor STATIC
    poly_synth/src/poly_synth_editor.cpp
    poly_synth/include/keel/examples/poly_synth_editor.hpp)
  add_library(keel::example_poly_synth_editor ALIAS keel_example_poly_synth_editor)
  target_link_libraries(keel_example_poly_synth_editor
    PUBLIC keel::example_poly_synth keel::presets keel::mod keel::ui_bind keel::ui_widgets keel::ui_core keel::ui_text keel::ui_paint keel::processor keel::params keel::base)
  keel_target_defaults(keel_example_poly_synth_editor)

  if(KEEL_BUILD_TESTS)
    keel_add_test(keel_poly_synth_editor_tests
      SOURCES poly_synth/tests/poly_synth_editor_test.cpp
      DEPENDS keel::example_poly_synth_editor keel::example_poly_synth keel::ui_bind keel::ui_text keel::processor keel::mod keel::base)
  endif()

  # keel-ui-demo: the editor in a standalone window, or rendered to a PNG.
  add_executable(keel_ui_demo ui_demo/main.cpp)
  target_link_libraries(keel_ui_demo PRIVATE
    keel::example_reference_chain_editor keel::example_reference_chain keel::example_poly_synth_editor keel::example_poly_synth
    keel::ui_platform keel::ui_gpu keel::image keel::events keel::processor keel::rt keel::base)
  keel_target_defaults(keel_ui_demo)
  set_target_properties(keel_ui_demo PROPERTIES OUTPUT_NAME "keel-ui-demo")
endif()
