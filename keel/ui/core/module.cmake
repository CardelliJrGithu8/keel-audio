keel_add_module(ui/core DEPENDS base state ui/paint ui/text)

# The image tests render a scene through the software backend and read the pixels back, as an
# editor-shot tool does. The module itself never sees a renderer; only its tests do.
if(TARGET keel_ui_core_tests)
  target_link_libraries(keel_ui_core_tests PRIVATE keel::ui_gpu keel::image)
endif()
