keel_add_module(ui/bind DEPENDS base rt state params mod processor presets ui/paint ui/text ui/core ui/widgets)

# The preset browser's picture renders through the software backend, as the widget gallery does.
# The module itself never sees a renderer; only its tests do.
if(TARGET keel_ui_bind_tests)
  target_link_libraries(keel_ui_bind_tests PRIVATE keel::ui_gpu keel::image)
endif()
