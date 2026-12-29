# keel-visual-showcase (docs/VISUAL_SYSTEM.md §8): every visual system's editor and the parametric
# look's vocabulary, rendered offscreen to PNG. Development only: no audio, no plug-in identity.
add_executable(keel_visual_showcase main.cpp card.cpp explorer.cpp vision.cpp)
target_link_libraries(keel_visual_showcase PRIVATE keel::ui_widgets keel::ui_gpu keel::ui_platform keel::ui_hotreload keel::image)
keel_target_defaults(keel_visual_showcase)
set_target_properties(keel_visual_showcase PROPERTIES OUTPUT_NAME "keel-visual-showcase"
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools/$<CONFIG>")
if(KEEL_BUILD_TESTS)
  # Every system and every variant renders, and every system reads (docs/VISUAL_SYSTEM.md §9): its
  # look's colours at WCAG AA, and every run of text, with the card closed and with its menu open
  # and a tooltip showing, at 4.5:1 from what is rendered under it. At 100 % and at 200 %, where
  # patterns and glass fall differently under the type.
  add_test(NAME keel_visual_showcase_renders
    COMMAND keel_visual_showcase --out "${CMAKE_CURRENT_BINARY_DIR}/showcase-$<CONFIG>" --scale 1)
  add_test(NAME keel_visual_showcase_renders_at_200
    COMMAND keel_visual_showcase --out "${CMAKE_CURRENT_BINARY_DIR}/showcase-200-$<CONFIG>" --scale 2)
  # Generated systems read as rendered, not only as specified: twenty-four from seed 1, each closed
  # and again with its menu open and a tooltip showing, every run of text at 4.5:1.
  add_test(NAME keel_visual_showcase_generated_concepts_read
    COMMAND keel_visual_showcase --out "${CMAKE_CURRENT_BINARY_DIR}/concepts-$<CONFIG>" --generate 24 --scale 1)
  # Every system made high-contrast (docs/VISUAL_SYSTEM.md §11) holds every word at 7:1 on its
  # pixels, closed and open.
  add_test(NAME keel_visual_showcase_high_contrast_reads
    COMMAND keel_visual_showcase --out "${CMAKE_CURRENT_BINARY_DIR}/high-contrast-$<CONFIG>" --high-contrast --scale 1)
  # The theme explorer (docs/VISUAL_SYSTEM.md §12) driven through its own controls without a
  # window: a start, a part, a colour typed and a channel dragged, a metric, a type role, undo and
  # redo, a rule met, high contrast shown, the three exports read back, a file followed, a concept.
  add_test(NAME keel_visual_showcase_explorer_check
    COMMAND keel_visual_showcase --explore-check "${CMAKE_CURRENT_BINARY_DIR}/explorer-$<CONFIG>")
  # Every state the card shows - values, switches, the selected tab, focus, a menu's highlight and
  # check, a list's chosen row and where its scroll bar stands - read for typical eyes and each of
  # the three dichromacies (docs/VISUAL_SYSTEM.md §13, §14): the systems, the systems made
  # high-contrast, and twenty-four generated concepts.
  add_test(NAME keel_visual_showcase_colour_vision
    COMMAND keel_visual_showcase --out "${CMAKE_CURRENT_BINARY_DIR}/colour-vision-$<CONFIG>" --colour-vision --scale 1)
  add_test(NAME keel_visual_showcase_colour_vision_high_contrast
    COMMAND keel_visual_showcase --out "${CMAKE_CURRENT_BINARY_DIR}/colour-vision-high-contrast-$<CONFIG>" --colour-vision --high-contrast --scale 1)
  add_test(NAME keel_visual_showcase_colour_vision_concepts
    COMMAND keel_visual_showcase --out "${CMAKE_CURRENT_BINARY_DIR}/colour-vision-concepts-$<CONFIG>" --colour-vision --generate 24 --scale 1)
  # The suites' base limit (keel_test_timeout): colour_vision_concepts, a median of 7 s, was cut off at 300 s on
  # both clang-cl legs of a gate beside three others on 2026-10-14.
  keel_test_timeout(showcase_timeout 900)
  set_tests_properties(keel_visual_showcase_renders keel_visual_showcase_renders_at_200 keel_visual_showcase_generated_concepts_read
    keel_visual_showcase_high_contrast_reads keel_visual_showcase_explorer_check keel_visual_showcase_colour_vision
    keel_visual_showcase_colour_vision_high_contrast keel_visual_showcase_colour_vision_concepts PROPERTIES TIMEOUT ${showcase_timeout})
endif()
