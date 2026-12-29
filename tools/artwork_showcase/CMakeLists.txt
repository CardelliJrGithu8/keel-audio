# Generated material assets exercised through the real scene, widgets and software renderer.
add_executable(keel_artwork_showcase main.cpp)
target_link_libraries(keel_artwork_showcase PRIVATE keel::ui_widgets keel::ui_gpu keel::image)
target_compile_definitions(keel_artwork_showcase PRIVATE "KEEL_ARTWORK_DIR=\"${KEEL_ROOT}/assets/visual-kit/v1\"")
keel_target_defaults(keel_artwork_showcase)
set_target_properties(keel_artwork_showcase PROPERTIES OUTPUT_NAME "keel-artwork-showcase"
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools/$<CONFIG>")
if(KEEL_BUILD_TESTS)
  add_test(NAME keel_artwork_showcase_renders
    COMMAND keel_artwork_showcase --out "${CMAKE_CURRENT_BINARY_DIR}/gallery-$<CONFIG>")
  set_tests_properties(keel_artwork_showcase_renders PROPERTIES TIMEOUT 120)
endif()
