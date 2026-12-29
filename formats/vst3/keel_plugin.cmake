# keel_add_vst3_plugin(<target> MODEL <type> HEADER <include> [EDITOR <type> EDITOR_HEADER <include>]
#                      [OUTPUT_NAME <name>] [DEPENDS <targets>...])
#
# Builds a .vst3 bundle for one processor::Model type. The entry translation unit is generated
# from entry.cpp.in so that product code never includes the VST3 headers; it expands
# KEEL_VST3_PLUGIN(MODEL), or KEEL_VST3_PLUGIN_WITH_EDITOR(MODEL, EDITOR) when an editor type (a
# ui::Editor subclass declared in EDITOR_HEADER) is given and the UI is built. The bundle follows
# the VST3 folder layout: <OUTPUT_NAME>.vst3/Contents/<arch>-win/<OUTPUT_NAME>.vst3 on Windows (x86_64-win
# or arm64-win), and <OUTPUT_NAME>.vst3/Contents/<arch>-linux/<OUTPUT_NAME>.so on Linux, where <arch> is
# the machine name uname -m gives (x86_64, aarch64, i386, armv7l). The module exports the three entry
# points and nothing else (keel_plugin_module_exports). The macOS bundle (Contents/MacOS with an
# Info.plist) arrives with that platform (M11); until then the module sits in Contents/MacOS as on the
# other platforms, unchecked.
include_guard(GLOBAL)
option(KEEL_VST3_MODULEINFO "Generate VST3 moduleinfo.json from the built binary (native Windows only)" ${WIN32})

# A single small metadata host serves all bundles in a build, including installed-SDK products.
# Keep it separate from KEEL_BUILD_TOOLS: bundle metadata is part of the plug-in build itself.
function(_keel_vst3_info_tool)
  if(TARGET keel_vst3_info_tool)
    return()
  endif()
  if(NOT WIN32 OR CMAKE_CROSSCOMPILING)
    message(FATAL_ERROR "Keel: moduleinfo generation needs a native Windows build. Set KEEL_VST3_MODULEINFO=OFF for cross-compilation and generate metadata on the target machine.")
  endif()
  get_property(info_source GLOBAL PROPERTY KEEL_SDK_VST3_INFO_SOURCE)
  get_property(guard_source GLOBAL PROPERTY KEEL_SDK_GUARD_SOURCE)
  if(NOT EXISTS "${info_source}")
    message(FATAL_ERROR "Keel: the VST3 metadata tool source is missing; reinstall the SDK")
  endif()
  add_executable(keel_vst3_info_tool "${info_source}" "$<$<CONFIG:Guarded>:${guard_source}>")
  target_link_libraries(keel_vst3_info_tool PRIVATE keel::base keel::state keel::vst3_interfaces)
  keel_target_defaults(keel_vst3_info_tool)
  set_target_properties(keel_vst3_info_tool PROPERTIES OUTPUT_NAME keel-vst3-info
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools/$<CONFIG>")
endfunction()

function(keel_add_vst3_plugin TARGET)
  cmake_parse_arguments(KP "" "MODEL;HEADER;OUTPUT_NAME;EDITOR;EDITOR_HEADER" "DEPENDS" ${ARGN})
  if(NOT KP_MODEL OR NOT KP_HEADER)
    message(FATAL_ERROR "keel_add_vst3_plugin(${TARGET}): MODEL and HEADER are required")
  endif()
  if(NOT KP_OUTPUT_NAME)
    set(KP_OUTPUT_NAME "${TARGET}")
  endif()
  set(KEEL_PLUGIN_MODEL "${KP_MODEL}")
  set(KEEL_PLUGIN_HEADER "${KP_HEADER}")
  if(KP_EDITOR AND KEEL_BUILD_UI)
    if(NOT KP_EDITOR_HEADER)
      message(FATAL_ERROR "keel_add_vst3_plugin(${TARGET}): EDITOR needs EDITOR_HEADER")
    endif()
    set(KEEL_PLUGIN_EDITOR_INCLUDE "#include <${KP_EDITOR_HEADER}>\n#include <keel/ui/bind/binding.hpp>")
    set(KEEL_PLUGIN_ENTRY_MACRO "KEEL_VST3_PLUGIN_WITH_EDITOR(${KP_MODEL}, ${KP_EDITOR})")
  else()
    set(KEEL_PLUGIN_EDITOR_INCLUDE "")
    set(KEEL_PLUGIN_ENTRY_MACRO "KEEL_VST3_PLUGIN(${KP_MODEL})")
  endif()
  set(entry_source "${CMAKE_CURRENT_BINARY_DIR}/${TARGET}_entry.cpp")
  get_property(entry_template GLOBAL PROPERTY KEEL_SDK_VST3_ENTRY_TEMPLATE)
  get_property(guard_source GLOBAL PROPERTY KEEL_SDK_GUARD_SOURCE)
  configure_file("${entry_template}" "${entry_source}" @ONLY)
  add_library(${TARGET} MODULE "${entry_source}" "$<$<CONFIG:Guarded>:${guard_source}>")
  target_link_libraries(${TARGET} PRIVATE keel::formats_vst3 ${KP_DEPENDS})
  keel_target_defaults(${TARGET})
  if(WIN32)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|aarch64")
      set(arch_dir "arm64-win")
    else()
      set(arch_dir "x86_64-win")
    endif()
    set(bundle_dir "${CMAKE_BINARY_DIR}/plugins/$<CONFIG>/${KP_OUTPUT_NAME}.vst3/Contents/${arch_dir}")
  elseif(APPLE)
    set(bundle_dir "${CMAKE_BINARY_DIR}/plugins/$<CONFIG>/${KP_OUTPUT_NAME}.vst3/Contents/MacOS")
  else()
    # The bundle's architecture folder is named as uname -m names the machine.
    string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" processor)
    if(processor MATCHES "^(x86_64|amd64)$")
      set(arch_dir "x86_64-linux")
    elseif(processor MATCHES "^(aarch64|arm64)$")
      set(arch_dir "aarch64-linux")
    elseif(processor MATCHES "^i[3-6]86$")
      set(arch_dir "i386-linux")
    elseif(processor MATCHES "^armv7")
      set(arch_dir "armv7l-linux")
    else()
      set(arch_dir "${processor}-linux")
    endif()
    set(bundle_dir "${CMAKE_BINARY_DIR}/plugins/$<CONFIG>/${KP_OUTPUT_NAME}.vst3/Contents/${arch_dir}")
  endif()
  # Inside the bundle the module is a shared library named for the platform: .vst3 on Windows (as the
  # SDK's own builds name it), .so on Linux; the bundle folder is <name>.vst3 everywhere.
  if(WIN32 OR APPLE)
    set(module_suffix ".vst3")
  else()
    set(module_suffix ".so")
  endif()
  set_target_properties(${TARGET} PROPERTIES
    OUTPUT_NAME "${KP_OUTPUT_NAME}"
    # The import library and .exp MSVC writes for a module go per target: two bundles of one
    # product (.clap and .vst3) share the output name and would otherwise race for one file.
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/${TARGET}_link"
    PREFIX ""
    SUFFIX "${module_suffix}"
    RUNTIME_OUTPUT_DIRECTORY "${bundle_dir}"
    LIBRARY_OUTPUT_DIRECTORY "${bundle_dir}")
  keel_plugin_module_exports(${TARGET} VST3)
  set_property(GLOBAL APPEND PROPERTY KEEL_VST3_PLUGINS ${TARGET})
  if(KEEL_VST3_MODULEINFO)
    _keel_vst3_info_tool()
    set(info_command "$<TARGET_FILE:keel_vst3_info_tool>")
    if(KEEL_SANITIZE MATCHES "address" AND KEEL_CLANG_RT_DIR)
      # vcvars may put MSVC's incompatible ASan DLL first on PATH. Executing a newly built
      # clang-cl tool must use the runtime matching the compiler that linked it.
      set(info_command "${CMAKE_COMMAND}" -E env --modify "PATH=path_list_prepend:${KEEL_CLANG_RT_DIR}"
        -- "$<TARGET_FILE:keel_vst3_info_tool>")
    endif()
    set(resources "${CMAKE_BINARY_DIR}/plugins/$<CONFIG>/${KP_OUTPUT_NAME}.vst3/Contents/Resources")
    add_dependencies(${TARGET} keel_vst3_info_tool)
    # If the generator changes, relink/regenerate. Declaring the byproduct also recovers a
    # deleted manifest under Ninja, even when only this individual plug-in target is built.
    set_property(TARGET ${TARGET} APPEND PROPERTY LINK_DEPENDS "$<TARGET_FILE:keel_vst3_info_tool>")
    add_custom_command(TARGET ${TARGET} POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${resources}"
      COMMAND ${info_command} "$<TARGET_FILE:${TARGET}>" "${resources}/moduleinfo.json"
      BYPRODUCTS "${resources}/moduleinfo.json"
      COMMENT "Describing the ${KP_OUTPUT_NAME} VST3 factory"
      VERBATIM)
    if(KEEL_BUILD_TESTS)
      add_test(NAME ${TARGET}_moduleinfo
        COMMAND ${info_command} --check "$<TARGET_FILE:${TARGET}>" "${resources}/moduleinfo.json")
      set_tests_properties(${TARGET}_moduleinfo PROPERTIES TIMEOUT 60)
    endif()
  endif()
endfunction()
