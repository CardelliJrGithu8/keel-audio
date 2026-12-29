# keel_add_installer_tools()
#
# The Windows installer's programs for this build (docs/INSTALLER.md): keel-installer-stub, the Setup
# program a product's payload is appended to, which is also what becomes the uninstaller, and keel-pack,
# which builds a Setup program from an installer spec. Both land in <build>/tools/<config>/, beside
# keel-render, where `keel package --installer` finds them. keel_installer_core holds what the two share
# and what the tests drive. Works in the checkout and against the installed SDK; does nothing off Windows.
function(keel_add_installer_tools)
  if(NOT WIN32 OR TARGET keel_installer_core)
    return()
  endif()
  get_property(_sources GLOBAL PROPERTY KEEL_SDK_INSTALLER_SOURCE_DIR)
  get_property(_guard GLOBAL PROPERTY KEEL_SDK_GUARD_SOURCE)
  foreach(_file text.cpp payload.cpp codec.cpp registry.cpp record.cpp engine.cpp stub_main.cpp wizard.cpp pack.cpp pack_main.cpp installer.manifest)
    if(NOT EXISTS "${_sources}/${_file}")
      message(FATAL_ERROR "keel_add_installer_tools: ${_file} is missing from the installer sources; reinstall the Keel SDK")
    endif()
  endforeach()

  add_library(keel_installer_core STATIC
    "${_sources}/text.cpp" "${_sources}/payload.cpp" "${_sources}/codec.cpp"
    "${_sources}/registry.cpp" "${_sources}/record.cpp" "${_sources}/engine.cpp")
  target_include_directories(keel_installer_core PUBLIC "${_sources}")
  # Windows itself provides everything: CNG hashing, the Compression API, the registry and the shell.
  target_link_libraries(keel_installer_core PUBLIC bcrypt cabinet advapi32 ole32 shell32 uuid)
  keel_target_defaults(keel_installer_core)

  # The Setup program runs no Keel runtime and no third-party code, and loads system DLLs from System32
  # only, even the ones its own imports name (/DEPENDENTLOADFLAG), before any code of its own runs.
  add_executable(keel_installer_stub WIN32 "${_sources}/stub_main.cpp" "${_sources}/wizard.cpp" "${_sources}/installer.manifest")
  target_link_libraries(keel_installer_stub PRIVATE keel_installer_core comctl32)
  keel_target_defaults(keel_installer_stub)
  if(MSVC)
    target_link_options(keel_installer_stub PRIVATE "/MANIFESTUAC:NO")
    # A sanitizer build imports its runtime DLL from the toolchain's folder, which System32-only
    # loading would refuse; the flag belongs to the programs that ship.
    if(NOT DEFINED KEEL_SANITIZE OR KEEL_SANITIZE STREQUAL "none")
      target_link_options(keel_installer_stub PRIVATE "/DEPENDENTLOADFLAG:0x800")
    endif()
  endif()
  set_target_properties(keel_installer_stub PROPERTIES OUTPUT_NAME keel-installer-stub
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools/$<CONFIG>")

  add_executable(keel_pack "${_sources}/pack_main.cpp" "${_sources}/pack.cpp" "$<$<CONFIG:Guarded>:${_guard}>")
  target_link_libraries(keel_pack PRIVATE keel_installer_core keel::state keel::base)
  keel_target_defaults(keel_pack)
  set_target_properties(keel_pack PROPERTIES OUTPUT_NAME keel-pack
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools/$<CONFIG>")
endfunction()
