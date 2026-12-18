# A native scene exercising the generated catalog and ordinary framework controls.
function(_keel_studio_catalog kit catalog)
  execute_process(COMMAND "${Python3_EXECUTABLE}" "${KEEL_ROOT}/scripts/generate_material_catalog.py"
    --manifest "${kit}/manifest.json" --out "${catalog}"
    RESULT_VARIABLE _catalog_result OUTPUT_VARIABLE _catalog_output ERROR_VARIABLE _catalog_error)
  if(NOT _catalog_result EQUAL 0)
    message(FATAL_ERROR "Material catalog failed: ${_catalog_output}${_catalog_error}")
  endif()
  file(GLOB _material_pngs CONFIGURE_DEPENDS "${kit}/*.png")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${kit}/manifest.json" "${KEEL_ROOT}/scripts/generate_material_catalog.py" ${_material_pngs})
endfunction()
set(_kit02 "${KEEL_ROOT}/assets/visual-kit/v2")
set(_kit03 "${KEEL_ROOT}/assets/visual-kit/v3")
set(_kit04 "${KEEL_ROOT}/assets/visual-kit/v4")
set(_catalog02 "${CMAKE_CURRENT_BINARY_DIR}/material_catalog02.hpp")
set(_catalog03 "${CMAKE_CURRENT_BINARY_DIR}/material_catalog03.hpp")
set(_catalog04 "${CMAKE_CURRENT_BINARY_DIR}/material_catalog04.hpp")
_keel_studio_catalog("${_kit02}" "${_catalog02}")
_keel_studio_catalog("${_kit03}" "${_catalog03}")
_keel_studio_catalog("${_kit04}" "${_catalog04}")
add_executable(keel_material_studio main.cpp "${_catalog02}" "${_catalog03}" "${_catalog04}")
target_include_directories(keel_material_studio PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(keel_material_studio PRIVATE keel::ui_widgets keel::ui_gpu keel::image)
target_compile_definitions(keel_material_studio PRIVATE
  "KEEL_MATERIAL_DIR=\"${_kit02}\"" "KEEL_MATERIAL_DIR03=\"${_kit03}\"" "KEEL_MATERIAL_DIR04=\"${_kit04}\"")
keel_target_defaults(keel_material_studio)
set_target_properties(keel_material_studio PROPERTIES OUTPUT_NAME "keel-material-studio"
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools/$<CONFIG>")
if(KEEL_BUILD_TESTS)
  add_test(NAME keel_material_catalog_tests
    COMMAND "${Python3_EXECUTABLE}" "${KEEL_ROOT}/scripts/material_catalog_test.py")
  add_test(NAME keel_material_studio_renders COMMAND keel_material_studio
    --out "${CMAKE_CURRENT_BINARY_DIR}/gallery-$<CONFIG>")
  add_test(NAME keel_material_studio_renders03 COMMAND keel_material_studio
    --kit 03 --out "${CMAKE_CURRENT_BINARY_DIR}/gallery03-$<CONFIG>")
  add_test(NAME keel_material_studio_renders04 COMMAND keel_material_studio
    --kit 04 --out "${CMAKE_CURRENT_BINARY_DIR}/gallery04-$<CONFIG>")
  set_tests_properties(keel_material_studio_renders keel_material_studio_renders03 keel_material_studio_renders04 PROPERTIES TIMEOUT 180)
endif()
