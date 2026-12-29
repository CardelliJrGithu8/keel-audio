keel_add_module(ui/platform DEPENDS base ui/paint ui/text ui/core ui/gpu WINDOWS_LIBS user32 gdi32 ole32 shell32 uiautomationcore)

# The tests drive the Windows drop target directly, with a data object of their own standing in for
# the desktop, so they reach the OLE half without a second process holding the mouse.
if(TARGET keel_ui_platform_tests)
  target_include_directories(keel_ui_platform_tests PRIVATE "${KEEL_ROOT}/keel/ui/platform/src")
  # The accessibility tests stand in for a UI Automation client, and ObjectFromLresult - how a
  # client turns a WM_GETOBJECT reply into an interface pointer - lives in oleacc. The bridge
  # itself needs none of it: it is a provider, not a client.
  if(WIN32)
    target_link_libraries(keel_ui_platform_tests PRIVATE oleacc)
  endif()
  # One accessibility test drives a real ui::Knob, because what it pins is that the large change a
  # client is told equals what the knob's own Page key moves. The module itself still does not
  # depend on the widgets; only its tests do.
  target_link_libraries(keel_ui_platform_tests PRIVATE keel::ui_widgets)
endif()
