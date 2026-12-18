# keel_add_standalone_app(<target> MODEL <type> HEADER <include> [EDITOR <type> EDITOR_HEADER <include>]
#                         [OUTPUT_NAME <name>] [DEPENDS <targets>...])
#
# Builds a standalone executable for one processor::Model type on the app shell: the generated
# main includes HEADER and expands KEEL_STANDALONE_APP(MODEL), or
# KEEL_STANDALONE_APP_WITH_EDITOR(MODEL, EDITOR) when an editor type is given and the UI is
# built. Executables land in <build>/apps/<config>/.
function(keel_add_standalone_app TARGET)
  cmake_parse_arguments(KA "" "MODEL;HEADER;OUTPUT_NAME;EDITOR;EDITOR_HEADER" "DEPENDS" ${ARGN})
  if(NOT KA_MODEL OR NOT KA_HEADER)
    message(FATAL_ERROR "keel_add_standalone_app(${TARGET}): MODEL and HEADER are required")
  endif()
  if(NOT KA_OUTPUT_NAME)
    set(KA_OUTPUT_NAME "${TARGET}")
  endif()
  set(KEEL_APP_HEADER "${KA_HEADER}")
  if(KA_EDITOR AND KEEL_BUILD_UI)
    if(NOT KA_EDITOR_HEADER)
      message(FATAL_ERROR "keel_add_standalone_app(${TARGET}): EDITOR needs EDITOR_HEADER")
    endif()
    set(KEEL_APP_EDITOR_INCLUDE "#include <${KA_EDITOR_HEADER}>")
    set(KEEL_APP_ENTRY_MACRO "KEEL_STANDALONE_APP_WITH_EDITOR(${KA_MODEL}, ${KA_EDITOR})")
  else()
    set(KEEL_APP_EDITOR_INCLUDE "")
    set(KEEL_APP_ENTRY_MACRO "KEEL_STANDALONE_APP(${KA_MODEL})")
  endif()
  set(main_source "${CMAKE_CURRENT_BINARY_DIR}/${TARGET}_main.cpp")
  get_property(main_template GLOBAL PROPERTY KEEL_SDK_APP_MAIN_TEMPLATE)
  get_property(guard_source GLOBAL PROPERTY KEEL_SDK_GUARD_SOURCE)
  configure_file("${main_template}" "${main_source}" @ONLY)
  add_executable(${TARGET} "${main_source}" "$<$<CONFIG:Guarded>:${guard_source}>")
  target_link_libraries(${TARGET} PRIVATE keel::app keel::formats_standalone keel::devices keel::processor keel::base ${KA_DEPENDS})
  keel_target_defaults(${TARGET})
  set_target_properties(${TARGET} PROPERTIES
    OUTPUT_NAME "${KA_OUTPUT_NAME}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/apps/$<CONFIG>")
  set_property(GLOBAL APPEND PROPERTY KEEL_STANDALONE_APPS ${TARGET})
endfunction()
