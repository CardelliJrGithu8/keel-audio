# Target helpers for a product's own tests and benchmarks, shared by the source tree and an installed
# SDK (docs/SDK.md). The files they compile into a product's executables are found through global
# properties that whichever of the two is in use has set - KEEL_SDK_TEST_MAIN, KEEL_SDK_BENCH_MAIN
# and KEEL_SDK_GUARD_SOURCE (cmake/keel_module.cmake in the tree, KeelConfig.cmake when installed) -
# so that one copy of each helper serves both, and neither reaches for KEEL_ROOT.

include_guard(GLOBAL)

# _keel_sdk_file(<out> <property>): the file a helper compiles in, or a configure error naming what
# is missing rather than a compile error about an empty path.
function(_keel_sdk_file out property)
  get_property(value GLOBAL PROPERTY ${property})
  if(NOT value)
    message(FATAL_ERROR "Keel: ${property} is not set; use Keel through find_package(Keel) or from its source tree (docs/SDK.md)")
  endif()
  set(${out} "${value}" PARENT_SCOPE)
endfunction()

# keel_test_timeout(<out> <seconds>): a suite's time limit, four times longer in a sanitizer build. A limit is
# there to catch a suite that hangs, not to measure its speed. AddressSanitizer runs a suite three to five times
# slower, and about fifteen times slower for one that feeds an instance a great many small blocks: High Wired
# Nerves' intelligence suite took 15 to 17 s in the compiler legs and 303 s under the sanitizer on 2026-10-03,
# where the limit was 300 s for every build. An installed SDK leaves KEEL_SANITIZE unset, and keeps the limit
# it is given.
#
# The base is 900 s since 2026-11-12 (the owner's choice, option B): suites on this machine run beside other
# sessions' gates, and a single-threaded suite simply gets a share of a core. On 2026-10-14 collision_lab_tests
# (median 14 s) and keel_bad_memory_tests were cut off at 300 s in one MSVC Release leg of Bad Memory's gate,
# and passing runs had reached 286 s. Across 1,444 gate legs since 2026-09-21 no timeout was a hang. The
# cost: a suite that does hang takes fifteen minutes to say so.
function(keel_test_timeout out seconds)
  if(DEFINED KEEL_SANITIZE AND NOT KEEL_SANITIZE STREQUAL "" AND NOT KEEL_SANITIZE STREQUAL "none")
    math(EXPR seconds "${seconds} * 4")
  endif()
  set(${out} ${seconds} PARENT_SCOPE)
endfunction()

# keel_add_test(<name> SOURCES <file>... [DEPENDS <target>...])
# A test executable using the Keel test harness. In the Guarded configuration the RT guard's
# allocation interposition is compiled into the executable (RS-8). Its limit is 900 s, four times that
# in a sanitizer build (keel_test_timeout).
function(keel_add_test NAME)
  cmake_parse_arguments(KT "" "" "SOURCES;DEPENDS" ${ARGN})
  _keel_sdk_file(test_main KEEL_SDK_TEST_MAIN)
  _keel_sdk_file(guard_source KEEL_SDK_GUARD_SOURCE)
  add_executable(${NAME} ${KT_SOURCES} "${test_main}" "$<$<CONFIG:Guarded>:${guard_source}>")
  target_link_libraries(${NAME} PRIVATE keel::testing keel::base ${KT_DEPENDS})
  keel_target_defaults(${NAME})
  add_test(NAME ${NAME} COMMAND ${NAME})
  keel_test_timeout(timeout 900)
  set_tests_properties(${NAME} PROPERTIES TIMEOUT ${timeout})
endfunction()

# keel_add_bench(<name> SOURCES <file>... [DEPENDS <target>...])
function(keel_add_bench NAME)
  cmake_parse_arguments(KB "" "" "SOURCES;DEPENDS" ${ARGN})
  _keel_sdk_file(bench_main KEEL_SDK_BENCH_MAIN)
  _keel_sdk_file(guard_source KEEL_SDK_GUARD_SOURCE)
  add_executable(${NAME} ${KB_SOURCES} "${bench_main}" "$<$<CONFIG:Guarded>:${guard_source}>")
  target_link_libraries(${NAME} PRIVATE keel::bench keel::base ${KB_DEPENDS})
  keel_target_defaults(${NAME})
  set_property(GLOBAL APPEND PROPERTY KEEL_BENCHMARKS ${NAME})
endfunction()

# keel_plugin_module_exports(<target> <format>): a plug-in module exports its format's entry points and
# nothing else (docs/PLUGIN_FORMATS.md, "What a module exports"). <format> is CLAP or VST3.
#
# A host loads many modules into one process. On Linux a shared library's own default-visibility symbols
# can be bound to another module's definition, and with a loader that resolves names globally one plug-in
# can call another's copy of yyjson or the standard library. Hidden visibility keeps Keel's and the module's
# own code out of the table, and lets calls inside the module bind directly; but libstdc++ marks its
# templates default and yyjson its API, so the list handed to the linker is what makes the table exact: a
# version script on Linux, an exported-symbols list on macOS. A Windows DLL already exports only what is
# marked for export. In a Guarded build this also keeps the RT guard's operator new and delete inside the
# module, where its own allocations go to them and no other module's do.
#
# With tests on, <target>_exports compares the built module's table with the entry points, both ways.
function(keel_plugin_module_exports target format)
  if(format STREQUAL "CLAP")
    set(symbols clap_entry)
  elseif(format STREQUAL "VST3" AND WIN32)
    set(symbols GetPluginFactory InitDll ExitDll)
  elseif(format STREQUAL "VST3" AND APPLE)
    set(symbols GetPluginFactory bundleEntry bundleExit)
  elseif(format STREQUAL "VST3")
    set(symbols GetPluginFactory ModuleEntry ModuleExit)
  else()
    message(FATAL_ERROR "keel_plugin_module_exports(${target}): format must be CLAP or VST3, not '${format}'")
  endif()
  set_target_properties(${target} PROPERTIES
    C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
  set(list_dir "${CMAKE_CURRENT_BINARY_DIR}/${target}_link")
  if(APPLE)
    list(TRANSFORM symbols PREPEND "_" OUTPUT_VARIABLE mangled)
    list(JOIN mangled "\n" body)
    file(WRITE "${list_dir}/exports.txt" "${body}\n")
    target_link_options(${target} PRIVATE "LINKER:-exported_symbols_list,${list_dir}/exports.txt")
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${list_dir}/exports.txt")
  elseif(NOT WIN32)
    list(JOIN symbols ";\n    " body)
    file(WRITE "${list_dir}/exports.map" "{\n  global:\n    ${body};\n  local:\n    *;\n};\n")
    target_link_options(${target} PRIVATE "LINKER:--version-script=${list_dir}/exports.map")
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${list_dir}/exports.map")
  endif()
  if(KEEL_BUILD_TESTS)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    get_property(check GLOBAL PROPERTY KEEL_SDK_EXPORTS_CHECK)
    if(Python3_EXECUTABLE AND check)
      list(JOIN symbols "," expected)
      add_test(NAME ${target}_exports
        COMMAND "${Python3_EXECUTABLE}" "${check}" "$<TARGET_FILE:${target}>" --expect "${expected}")
      set_tests_properties(${target}_exports PROPERTIES TIMEOUT 60)
    endif()
  endif()
endfunction()
