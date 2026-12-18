# app: the standalone application shell (docs/PLUGIN_FORMATS.md §4). Links the UI when it is
# built (KEEL_HAS_UI) and runs headless otherwise.
keel_add_module(app DIR "${KEEL_ROOT}/app"
  DEPENDS base rt audio events state params processor presets devices formats/standalone
  OPTIONAL_DEPENDS ui/paint ui/text ui/core ui/gpu ui/platform ui/widgets ui/bind)
if(KEEL_BUILD_UI)
  target_compile_definitions(keel_app PUBLIC KEEL_HAS_UI=1)
endif()
