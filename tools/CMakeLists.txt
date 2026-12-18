# Command-line tools (Ring 6, docs/ARCHITECTURE.md §4). Executables carry the RT guard in Guarded builds.

# Examples and products have registered by now. The installed SDK uses the same helper.
keel_add_render_tool(keel_render_tool)

# The validator plays a model that takes notes, and says so when a render is silent all the same: an
# instrument fed noise alone renders silence, and its partition check then passed on nothing (found by
# the Chaos Engine session, 2026-11-13). The poly synth is the instrument at hand; the echo has no
# note input and is validated as before. (The gain and the reference chain have one, and are played.)
if(KEEL_BUILD_TESTS AND TARGET keel_example_poly_synth)
  add_test(NAME keel_render_validate_plays_an_instrument COMMAND keel_render_tool --validate keel.PolySynth --cycles 1)
  set_tests_properties(keel_render_validate_plays_an_instrument PROPERTIES
    PASS_REGULAR_EXPRESSION "notes: 4 played and released.*block-partition independence: bit-identical under both plans.*PASS: 0 failure"
    FAIL_REGULAR_EXPRESSION "NOT CHECKED;FAIL")
  # With no note the instrument is silent, and the validator says the comparison was not made.
  add_test(NAME keel_render_validate_says_when_it_compared_silence
    COMMAND keel_render_tool --validate keel.PolySynth --cycles 1 --no-notes)
  set_tests_properties(keel_render_validate_says_when_it_compared_silence PROPERTIES
    PASS_REGULAR_EXPRESSION "block-partition independence: NOT CHECKED.*PASS: 0 failure.s., 1 check.s. not made"
    FAIL_REGULAR_EXPRESSION "notes: ;bit-identical under both plans;FAIL")
  add_test(NAME keel_render_validate_plays_no_note_to_an_effect COMMAND keel_render_tool --validate keel.Echo --cycles 1)
  set_tests_properties(keel_render_validate_plays_no_note_to_an_effect PROPERTIES
    PASS_REGULAR_EXPRESSION "block-partition independence: bit-identical under both plans.*PASS: 0 failure"
    FAIL_REGULAR_EXPRESSION "notes: ;NOT CHECKED;FAIL")
endif()

# The Windows installer's programs and tests (docs/INSTALLER.md).
add_subdirectory(installer)
if(KEEL_BUILD_UI)
  add_subdirectory(theme_explorer)
  add_subdirectory(visual_showcase)
  add_subdirectory(artwork_showcase)
  add_subdirectory(material_studio)
endif()

# The keel CLI (tools/keel, Python; docs/TOOLING.md): its unit tests run under ctest. The tests
# that need built tools find them through KEEL_BUILD_DIR and skip when they are missing.
if(KEEL_BUILD_TESTS AND Python3_EXECUTABLE)
  add_test(NAME keel_cli_tests
    COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${KEEL_ROOT}/tools/keel/tests" -t "${KEEL_ROOT}/tools/keel" -v)
  set_tests_properties(keel_cli_tests PROPERTIES ENVIRONMENT "KEEL_BUILD_DIR=${CMAKE_BINARY_DIR};KEEL_CONFIG=$<CONFIG>;KEEL_ROOT=${KEEL_ROOT}")
  # scripts/cleanup_guard.py: what the SDK scripts ask before they delete a directory, so that none
  # can take a worktree or a clone with it (Codex's lives in the main checkout's build folder).
  add_test(NAME keel_cleanup_guard_test COMMAND "${Python3_EXECUTABLE}" "${KEEL_ROOT}/scripts/cleanup_guard_test.py")
  # scripts/verify.py (docs/VERIFICATION.md): what a change reaches, which level it needs, when a recorded
  # result may be reused, what the governor allows. Its decisions are tested on made-up graphs.
  add_test(NAME keel_verify_tests COMMAND "${Python3_EXECUTABLE}" "${KEEL_ROOT}/scripts/verify_test.py")
endif()

# keel-vst3-editor-probe (docs/hosts/README.md): loads built bundles as DLLs and opens their editors
# the way a host does - createView and attached, the two calls the VST3 SDK validator never makes,
# which is why Live could refuse an editor the validator had just passed 47 tests on. It loads every
# bundle it is given at once, as a host does, because one process with one copy of the code cannot
# show what several statically linked bundles do to each other.
if(WIN32 AND KEEL_BUILD_UI AND TARGET keel_reference_chain_vst3 AND TARGET keel_poly_synth_vst3)
  # No RT guard source: the probe is a host, not an audio path, and allocates freely on its own thread.
  add_executable(keel_vst3_editor_probe vst3/editor_probe.cpp)
  target_link_libraries(keel_vst3_editor_probe PRIVATE keel::vst3_interfaces)
  keel_target_defaults(keel_vst3_editor_probe)
  set_target_properties(keel_vst3_editor_probe PROPERTIES OUTPUT_NAME keel-vst3-editor-probe
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools/$<CONFIG>")
  if(KEEL_BUILD_TESTS)
    # Both editor-bearing examples together: the Zoom policy and the Reflow one, in one process.
    add_test(NAME keel_vst3_editor_views
      COMMAND keel_vst3_editor_probe "$<TARGET_FILE:keel_reference_chain_vst3>" "$<TARGET_FILE:keel_poly_synth_vst3>")
    set_tests_properties(keel_vst3_editor_views PROPERTIES TIMEOUT 180)
  endif()
endif()
