keel_add_module(ui/widgets DEPENDS base ui/paint ui/text ui/core BENCH_DEPENDS ui/gpu image)

# The gallery screenshot test renders through the software backend.
if(TARGET keel_ui_widgets_tests)
  target_link_libraries(keel_ui_widgets_tests PRIVATE keel::ui_gpu keel::image)
  target_compile_definitions(keel_ui_widgets_tests PRIVATE "KEEL_UI_WIDGETS_TEST_DIR=\"${KEEL_ROOT}/keel/ui/widgets/tests\"")
endif()
