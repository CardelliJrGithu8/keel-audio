# libFuzzer targets (ADR-0016, docs/TESTING.md): one per parser that reads untrusted bytes. Built
# when KEEL_BUILD_FUZZERS is on with a Clang compiler (the win-clangcl-fuzz preset); run with
# `keel fuzz`, which feeds each target its seed corpus under corpus/<name>.
if(NOT KEEL_BUILD_FUZZERS)
  return()
endif()
if(NOT KEEL_COMPILER_IS_CLANG)
  message(WARNING "KEEL_BUILD_FUZZERS needs a Clang compiler (libFuzzer); the fuzz targets are skipped")
  return()
endif()

keel_add_fuzzer(keel_fuzz_state_json SOURCES fuzz_state_json.cpp DEPENDS keel::state)
keel_add_fuzzer(keel_fuzz_state_binary SOURCES fuzz_state_binary.cpp DEPENDS keel::state)
if(TARGET keel::example_poly_synth)
  keel_add_fuzzer(keel_fuzz_preset SOURCES fuzz_preset.cpp DEPENDS keel::presets keel::processor keel::example_poly_synth)
endif()
keel_add_fuzzer(keel_fuzz_midi SOURCES fuzz_midi.cpp DEPENDS keel::events)
keel_add_fuzzer(keel_fuzz_image SOURCES fuzz_image.cpp DEPENDS keel::image)
keel_add_fuzzer(keel_fuzz_audiofile SOURCES fuzz_audiofile.cpp DEPENDS keel::audiofile)
keel_add_fuzzer(keel_fuzz_config SOURCES fuzz_config.cpp DEPENDS keel::app)
if(TARGET keel::example_poly_synth)
  keel_add_fuzzer(keel_fuzz_params_text SOURCES fuzz_params_text.cpp DEPENDS keel::params keel::processor keel::example_poly_synth)
endif()
if(KEEL_BUILD_UI)
  keel_add_fuzzer(keel_fuzz_theme SOURCES fuzz_theme.cpp DEPENDS keel::ui_core)
  keel_add_fuzzer(keel_fuzz_visual_design SOURCES fuzz_visual_design.cpp DEPENDS keel::ui_core)
endif()
if(WIN32)
  # The Windows installer's parsers, compiled from its sources: a fuzzers build builds no tools.
  keel_add_fuzzer(keel_fuzz_installer SOURCES fuzz_installer.cpp
    "${KEEL_ROOT}/tools/installer/src/payload.cpp" "${KEEL_ROOT}/tools/installer/src/record.cpp"
    "${KEEL_ROOT}/tools/installer/src/text.cpp")
  target_include_directories(keel_fuzz_installer PRIVATE "${KEEL_ROOT}/tools/installer/src")
endif()
