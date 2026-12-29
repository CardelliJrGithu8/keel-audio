# Development-only original visual design explorer. No processor or plug-in identity.
add_executable(keel_theme_explorer main.cpp showcase.cpp showcase.hpp)
target_link_libraries(keel_theme_explorer PRIVATE keel::ui_platform keel::ui_widgets keel::image)
keel_target_defaults(keel_theme_explorer)
set_target_properties(keel_theme_explorer PROPERTIES OUTPUT_NAME "keel-theme-explorer")
if(KEEL_BUILD_TESTS)
  add_test(NAME keel_theme_explorer_verify
    COMMAND keel_theme_explorer --verify "${CMAKE_CURRENT_BINARY_DIR}/verify-$<CONFIG>")
endif()
