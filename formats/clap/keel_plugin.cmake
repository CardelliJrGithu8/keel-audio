# keel_add_clap_plugin(<target> MODEL <type> HEADER <include> [EDITOR <type> EDITOR_HEADER <include>]
#                      [OUTPUT_NAME <name>] [DEPENDS <targets>...])
#
# Builds a .clap bundle (a shared module) for one processor::Model type. The entry translation
# unit is generated from entry.cpp.in so that product code never includes the CLAP headers; the
# generated file includes HEADER and expands KEEL_CLAP_PLUGIN(MODEL), or
# KEEL_CLAP_PLUGIN_WITH_EDITOR(MODEL, EDITOR) when an editor type (a ui::Editor subclass declared
# in EDITOR_HEADER) is given and the UI is built. On Windows the module is a DLL named
# <OUTPUT_NAME>.clap; on macOS and Linux the same file name inside the platform's bundle layout
# arrives with those platforms' packaging (ROADMAP M7/M14).
function(keel_add_clap_plugin TARGET)
  cmake_parse_arguments(KP "" "MODEL;HEADER;OUTPUT_NAME;EDITOR;EDITOR_HEADER" "DEPENDS" ${ARGN})
  if(NOT KP_MODEL OR NOT KP_HEADER)
    message(FATAL_ERROR "keel_add_clap_plugin(${TARGET}): MODEL and HEADER are required")
  endif()
  if(NOT KP_OUTPUT_NAME)
    set(KP_OUTPUT_NAME "${TARGET}")
  endif()
  set(KEEL_PLUGIN_MODEL "${KP_MODEL}")
  set(KEEL_PLUGIN_HEADER "${KP_HEADER}")
  if(KP_EDITOR AND KEEL_BUILD_UI)
    if(NOT KP_EDITOR_HEADER)
      message(FATAL_ERROR "keel_add_clap_plugin(${TARGET}): EDITOR needs EDITOR_HEADER")
    endif()
    set(KEEL_PLUGIN_EDITOR_INCLUDE "#include <${KP_EDITOR_HEADER}>\n#include <keel/ui/bind/binding.hpp>")
    set(KEEL_PLUGIN_ENTRY_MACRO "KEEL_CLAP_PLUGIN_WITH_EDITOR(${KP_MODEL}, ${KP_EDITOR})")
  else()
    set(KEEL_PLUGIN_EDITOR_INCLUDE "")
    set(KEEL_PLUGIN_ENTRY_MACRO "KEEL_CLAP_PLUGIN(${KP_MODEL})")
  endif()
  set(entry_source "${CMAKE_CURRENT_BINARY_DIR}/${TARGET}_entry.cpp")
  get_property(entry_template GLOBAL PROPERTY KEEL_SDK_CLAP_ENTRY_TEMPLATE)
  get_property(guard_source GLOBAL PROPERTY KEEL_SDK_GUARD_SOURCE)
  configure_file("${entry_template}" "${entry_source}" @ONLY)
  add_library(${TARGET} MODULE "${entry_source}" "$<$<CONFIG:Guarded>:${guard_source}>")
  target_link_libraries(${TARGET} PRIVATE keel::formats_clap ${KP_DEPENDS})
  keel_target_defaults(${TARGET})
  set_target_properties(${TARGET} PROPERTIES
    OUTPUT_NAME "${KP_OUTPUT_NAME}"
    # The import library and .exp MSVC writes for a module go per target: two bundles of one
    # product (.clap and .vst3) share the output name and would otherwise race for one file.
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/${TARGET}_link"
    PREFIX ""
    SUFFIX ".clap"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/$<CONFIG>"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/$<CONFIG>")
  keel_plugin_module_exports(${TARGET} CLAP)
  set_property(GLOBAL APPEND PROPERTY KEEL_CLAP_PLUGINS ${TARGET})
endfunction()
