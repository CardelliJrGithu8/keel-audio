# Plugin-format adapters (Ring 5, docs/ARCHITECTURE.md §11, ADR-0010). Each adapter is a static
# library that owns its SDK usage; bundle targets link exactly one adapter.

add_library(keel_formats_clap STATIC
  clap/src/plugin.cpp
  clap/src/preset_discovery.cpp)
target_sources(keel_formats_clap PUBLIC FILE_SET HEADERS BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/clap/include"
  FILES clap/include/keel/formats/clap/plugin.hpp)
add_library(keel::formats_clap ALIAS keel_formats_clap)
set_target_properties(keel_formats_clap PROPERTIES EXPORT_NAME formats_clap)
set_property(GLOBAL APPEND PROPERTY KEEL_SDK_TARGETS keel_formats_clap)
target_link_libraries(keel_formats_clap
  PUBLIC keel::processor keel::params keel::events keel::state keel::presets keel::audio keel::rt keel::base keel::clap_headers)
if(KEEL_BUILD_UI)
  # The clap.gui extension hosts a ui::Editor in an embedded window.
  target_link_libraries(keel_formats_clap PUBLIC keel::ui_bind keel::ui_platform keel::ui_gpu keel::ui_core keel::ui_text keel::ui_paint)
  target_compile_definitions(keel_formats_clap PUBLIC KEEL_HAS_UI=1)
endif()
keel_target_defaults(keel_formats_clap)

include("${CMAKE_CURRENT_SOURCE_DIR}/clap/keel_plugin.cmake")

# The standalone adapter is a module in its own right (tests and benchmarks are collected the
# module way); the application shell that uses it lives in app/.
include("${CMAKE_CURRENT_SOURCE_DIR}/standalone/module.cmake")

# The VST3 adapter: the interfaces implemented directly on the vendored headers (ADR-0010).
add_library(keel_formats_vst3 STATIC
  vst3/src/plugin.cpp
  vst3/src/iids.cpp
  vst3/src/main_thread.cpp)
target_sources(keel_formats_vst3 PUBLIC FILE_SET HEADERS BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/vst3/include"
  FILES vst3/include/keel/formats/vst3/plugin.hpp)
add_library(keel::formats_vst3 ALIAS keel_formats_vst3)
set_target_properties(keel_formats_vst3 PROPERTIES EXPORT_NAME formats_vst3)
set_property(GLOBAL APPEND PROPERTY KEEL_SDK_TARGETS keel_formats_vst3)
target_link_libraries(keel_formats_vst3
  PUBLIC keel::processor keel::params keel::events keel::state keel::presets keel::audio keel::rt keel::base keel::vst3_interfaces)
if(KEEL_BUILD_UI)
  target_link_libraries(keel_formats_vst3 PUBLIC keel::ui_bind keel::ui_platform keel::ui_gpu keel::ui_core keel::ui_text keel::ui_paint)
  target_compile_definitions(keel_formats_vst3 PUBLIC KEEL_HAS_UI=1)
endif()
# The SDK headers select their platform from these; RELEASE silences their debug assertions.
target_compile_definitions(keel_formats_vst3 PUBLIC $<$<CONFIG:Debug>:DEVELOPMENT=1> $<$<NOT:$<CONFIG:Debug>>:RELEASE=1>)
keel_target_defaults(keel_formats_vst3)

include("${CMAKE_CURRENT_SOURCE_DIR}/vst3/keel_plugin.cmake")

# The adapter tests and the examples' bundles (KEEL_BUILD_EXAMPLES): both drive the example products.
if(KEEL_BUILD_EXAMPLES)
  if(KEEL_BUILD_TESTS)
    keel_add_test(keel_formats_vst3_tests
      SOURCES vst3/tests/vst3_adapter_test.cpp
      DEPENDS keel::formats_vst3 keel::example_reference_chain keel::example_poly_synth keel::processor keel::rt)
    if(KEEL_BUILD_UI)
      target_link_libraries(keel_formats_vst3_tests PRIVATE keel::example_reference_chain_editor)
    endif()
    if(KEEL_VST3_MODULEINFO AND WIN32 AND Python3_EXECUTABLE)
      add_library(keel_vst3_metadata_fixture_model INTERFACE)
      target_include_directories(keel_vst3_metadata_fixture_model INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/vst3/tests")
      keel_add_vst3_plugin(keel_vst3_metadata_fixture
        MODEL keel::formats::vst3::testing::MetadataModel HEADER module_info_fixture.hpp
        OUTPUT_NAME "Keel Metadata Ω" DEPENDS keel_vst3_metadata_fixture_model)
      add_test(NAME keel_vst3_metadata_tests
        COMMAND "${Python3_EXECUTABLE}" "${KEEL_ROOT}/scripts/vst3_metadata_test.py"
          --tool "$<TARGET_FILE:keel_vst3_info_tool>" --binary "$<TARGET_FILE:keel_vst3_metadata_fixture>"
          --manifest "${CMAKE_BINARY_DIR}/plugins/$<CONFIG>/Keel Metadata Ω.vst3/Contents/Resources/moduleinfo.json")
      set_tests_properties(keel_vst3_metadata_tests PROPERTIES TIMEOUT 120)
    endif()
  endif()

  if(KEEL_BUILD_TESTS)
    keel_add_test(keel_formats_clap_tests
      SOURCES clap/tests/clap_adapter_test.cpp
      DEPENDS keel::formats_clap keel::example_reference_chain keel::example_poly_synth keel::processor keel::rt)
    if(KEEL_BUILD_UI)
      target_link_libraries(keel_formats_clap_tests PRIVATE keel::example_reference_chain_editor)
    endif()
  endif()

  # The reference chain as a .clap bundle: the first end-to-end artifact of M5.
  if(KEEL_BUILD_UI)
    keel_add_clap_plugin(keel_reference_chain_clap
      MODEL keel::examples::ReferenceChain
      HEADER keel/examples/reference_chain.hpp
      EDITOR keel::examples::ReferenceChainEditor
      EDITOR_HEADER keel/examples/reference_chain_editor.hpp
      OUTPUT_NAME "Keel Reference Chain"
      DEPENDS keel::example_reference_chain keel::example_reference_chain_editor)
  else()
    keel_add_clap_plugin(keel_reference_chain_clap
      MODEL keel::examples::ReferenceChain
      HEADER keel/examples/reference_chain.hpp
      OUTPUT_NAME "Keel Reference Chain"
      DEPENDS keel::example_reference_chain)
  endif()

  # The same product as a .vst3 bundle (M8).
  if(KEEL_BUILD_UI)
    keel_add_vst3_plugin(keel_reference_chain_vst3
      MODEL keel::examples::ReferenceChain
      HEADER keel/examples/reference_chain.hpp
      EDITOR keel::examples::ReferenceChainEditor
      EDITOR_HEADER keel/examples/reference_chain_editor.hpp
      OUTPUT_NAME "Keel Reference Chain"
      DEPENDS keel::example_reference_chain keel::example_reference_chain_editor)
  else()
    keel_add_vst3_plugin(keel_reference_chain_vst3
      MODEL keel::examples::ReferenceChain
      HEADER keel/examples/reference_chain.hpp
      OUTPUT_NAME "Keel Reference Chain"
      DEPENDS keel::example_reference_chain)
  endif()
  # The bundle's layout, written out here rather than taken from the target, so that a change to
  # keel_add_vst3_plugin that moved or renamed the module fails (KR-07: a Linux host that follows the
  # layout looks for Contents/<arch>-linux/<name>.so and would not see a module named .vst3). The test
  # compares the path the build writes the module to with this one, and then checks the file is there:
  # a module left at the right path by an earlier build would pass a check of the file alone (it did,
  # in the planted fault of 2026-12-14).
  if(KEEL_BUILD_TESTS AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    if(WIN32)
      set(_keel_module "Contents/x86_64-win/Keel Reference Chain.vst3")
    elseif(NOT APPLE)
      set(_keel_module "Contents/x86_64-linux/Keel Reference Chain.so")
    endif()
    if(DEFINED _keel_module)
      set(_keel_check "${CMAKE_CURRENT_BINARY_DIR}/keel_vst3_bundle_layout.cmake")
      file(WRITE "${_keel_check}" [=[
if(NOT ACTUAL STREQUAL EXPECTED)
  message(FATAL_ERROR "the module is built as\n  ${ACTUAL}\nand the layout wants\n  ${EXPECTED}")
endif()
if(NOT EXISTS "${EXPECTED}")
  message(FATAL_ERROR "no module at ${EXPECTED}")
endif()
message(STATUS "module at ${EXPECTED}")
]=])
      add_test(NAME keel_vst3_bundle_layout
        COMMAND "${CMAKE_COMMAND}" "-DACTUAL=$<TARGET_FILE:keel_reference_chain_vst3>"
                "-DEXPECTED=${CMAKE_BINARY_DIR}/plugins/$<CONFIG>/Keel Reference Chain.vst3/${_keel_module}"
                -P "${_keel_check}")
      set_tests_properties(keel_vst3_bundle_layout PROPERTIES TIMEOUT 60)
    endif()
  endif()

  # The poly synth as .clap and .vst3 bundles, with its editor and factory presets when the UI is built (M16).
  set(KEEL_POLY_SYNTH_EDITOR_ARGS "")
  set(KEEL_POLY_SYNTH_EDITOR_LIBS "")
  if(KEEL_BUILD_UI)
    set(KEEL_POLY_SYNTH_EDITOR_ARGS EDITOR keel::examples::PolySynthEditor EDITOR_HEADER keel/examples/poly_synth_editor.hpp)
    set(KEEL_POLY_SYNTH_EDITOR_LIBS keel::example_poly_synth_editor)
  endif()
  keel_add_clap_plugin(keel_poly_synth_clap
    MODEL keel::examples::PolySynth
    HEADER keel/examples/poly_synth.hpp
    ${KEEL_POLY_SYNTH_EDITOR_ARGS}
    OUTPUT_NAME "Keel Poly Synth"
    DEPENDS keel::example_poly_synth ${KEEL_POLY_SYNTH_EDITOR_LIBS})
  keel_add_vst3_plugin(keel_poly_synth_vst3
    MODEL keel::examples::PolySynth
    HEADER keel/examples/poly_synth.hpp
    ${KEEL_POLY_SYNTH_EDITOR_ARGS}
    OUTPUT_NAME "Keel Poly Synth"
    DEPENDS keel::example_poly_synth ${KEEL_POLY_SYNTH_EDITOR_LIBS})

  # The spectral freeze as .clap and .vst3 bundles (M12; no editor).
  keel_add_clap_plugin(keel_spectral_freeze_clap
    MODEL keel::examples::SpectralFreeze
    HEADER keel/examples/spectral_freeze.hpp
    OUTPUT_NAME "Keel Spectral Freeze"
    DEPENDS keel::example_spectral_freeze)
  keel_add_vst3_plugin(keel_spectral_freeze_vst3
    MODEL keel::examples::SpectralFreeze
    HEADER keel/examples/spectral_freeze.hpp
    OUTPUT_NAME "Keel Spectral Freeze"
    DEPENDS keel::example_spectral_freeze)

  # The granular sketch as .clap and .vst3 bundles (M12; no editor).
  keel_add_clap_plugin(keel_granular_sketch_clap
    MODEL keel::examples::GranularSketch
    HEADER keel/examples/granular_sketch.hpp
    OUTPUT_NAME "Keel Granular Sketch"
    DEPENDS keel::example_granular_sketch)
  keel_add_vst3_plugin(keel_granular_sketch_vst3
    MODEL keel::examples::GranularSketch
    HEADER keel/examples/granular_sketch.hpp
    OUTPUT_NAME "Keel Granular Sketch"
    DEPENDS keel::example_granular_sketch)
endif()
