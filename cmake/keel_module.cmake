# Module target definitions, and the fuzzer, Catch2 and finalisation helpers of the source tree.
# The test and benchmark helpers a product uses live in cmake/keel_targets.cmake, which an installed
# SDK shares. See docs/ARCHITECTURE.md §17, docs/adr/0002-rings-and-dependency-rules.md and docs/SDK.md.

include_guard(GLOBAL)

set(KEEL_GUARD_SOURCE "${KEEL_ROOT}/keel/base/src/guard/guard_new.cpp")
set(KEEL_TEST_MAIN "${KEEL_ROOT}/keel/testing/main/test_main.cpp")
set(KEEL_BENCH_MAIN "${KEEL_ROOT}/keel/bench/main/bench_main.cpp")
# The same files for the helpers an installed SDK shares with this tree (cmake/keel_targets.cmake),
# which find them through these properties rather than through KEEL_ROOT.
set_property(GLOBAL PROPERTY KEEL_SDK_GUARD_SOURCE "${KEEL_GUARD_SOURCE}")
set_property(GLOBAL PROPERTY KEEL_SDK_TEST_MAIN "${KEEL_TEST_MAIN}")
set_property(GLOBAL PROPERTY KEEL_SDK_BENCH_MAIN "${KEEL_BENCH_MAIN}")
include(keel_targets)

# keel_add_module(<name> [DIR <directory>] [DEPENDS <module>...] [OPTIONAL_DEPENDS <module>...]
#                 [BENCH_DEPENDS <module>...] [WINDOWS_LIBS <lib>...] [MACOS_FRAMEWORKS <fw>...]
#                 [LINUX_LIBS <lib>...])
# BENCH_DEPENDS names extra modules the module's benchmarks link (a renderer for UI benchmarks).
# OPTIONAL_DEPENDS names modules linked only when they exist in this build (the UI for the app
# shell); the layering check allows their includes, which the module guards with a define.
# DIR places the module outside keel/ (the Edge ring: devices/core); the layering check follows.
#
# Creates the static library keel_<name> (alias keel::<name>, exported under the same name) from
# keel/<name>/src/*.cpp plus the platform directory for the host (src/windows, src/posix +
# src/macos, src/posix + src/linux). Its public headers are the target's HEADERS file set, which
# gives the right include path in the build tree and in an installed SDK alike, installs with the
# target, and is compiled header by header where CMAKE_VERIFY_INTERFACE_HEADER_SETS is on. A header
# that is not meant to compile alone declares it on a line of its own near the top -
# `// keel:fragment <keel/simd/vec.hpp>` for a piece another header includes after declaring what it
# specialises, `// keel:fragment keel_add_simd_kernels` for a header only per-target kernel units
# include - and goes into a set of its own, `fragments`, installed but not verified. The claim is
# checked instead: scripts/sdk_audit.py fails a fragment included by anything but what it names.
# Dependencies are linked PUBLIC so that transitive headers compile; scripts/check_layering.py
# enforces that a module's own includes stay within its declared DEPENDS.
# Tests in keel/<name>/tests/*_test.cpp and benchmarks in keel/<name>/bench/*_bench.cpp are
# collected into keel_<name>_tests and keel_<name>_bench automatically.
function(keel_add_module NAME)
  cmake_parse_arguments(KM "" "DIR" "DEPENDS;OPTIONAL_DEPENDS;BENCH_DEPENDS;WINDOWS_LIBS;MACOS_FRAMEWORKS;LINUX_LIBS" ${ARGN})
  if(KM_DIR)
    set(dir "${KM_DIR}")
  else()
    set(dir "${KEEL_ROOT}/keel/${NAME}")
  endif()
  # Nested modules (ui/paint) keep the slash in their directory and manifest name; targets,
  # aliases and properties use the flattened form (keel_ui_paint, keel::ui_paint).
  string(REPLACE "/" "_" flat "${NAME}")
  set(target "keel_${flat}")

  file(GLOB sources CONFIGURE_DEPENDS "${dir}/src/*.cpp")
  if(WIN32)
    file(GLOB platform_sources CONFIGURE_DEPENDS "${dir}/src/windows/*.cpp")
  elseif(APPLE)
    file(GLOB platform_sources CONFIGURE_DEPENDS "${dir}/src/posix/*.cpp" "${dir}/src/macos/*.cpp" "${dir}/src/macos/*.mm")
  else()
    file(GLOB platform_sources CONFIGURE_DEPENDS "${dir}/src/posix/*.cpp" "${dir}/src/linux/*.cpp")
  endif()
  list(APPEND sources ${platform_sources})
  file(GLOB_RECURSE headers CONFIGURE_DEPENDS "${dir}/include/*.hpp")
  # A header that is not meant to compile alone says so near its top (see below); only its first
  # couple of kilobytes are read.
  set(fragments "")
  foreach(header IN LISTS headers)
    file(STRINGS "${header}" marker LIMIT_INPUT 2048 LIMIT_COUNT 1 REGEX "^// keel:fragment ")
    if(marker)
      list(APPEND fragments "${header}")
    endif()
  endforeach()
  if(fragments)
    list(REMOVE_ITEM headers ${fragments})
  endif()

  if(sources)
    add_library(${target} STATIC ${sources})
    set(_scope PUBLIC)
  else()
    add_library(${target} INTERFACE)
    set(_scope INTERFACE)
  endif()
  target_sources(${target} ${_scope} FILE_SET HEADERS BASE_DIRS "${dir}/include" FILES ${headers})
  if(fragments)
    target_sources(${target} ${_scope} FILE_SET fragments TYPE HEADERS BASE_DIRS "${dir}/include" FILES ${fragments})
    set_property(TARGET ${target} PROPERTY INTERFACE_HEADER_SETS_TO_VERIFY HEADERS)
  endif()
  add_library(keel::${flat} ALIAS ${target})
  set_target_properties(${target} PROPERTIES EXPORT_NAME ${flat})
  set_property(GLOBAL APPEND PROPERTY KEEL_SDK_TARGETS ${target})

  foreach(dep ${KM_DEPENDS})
    string(REPLACE "/" "_" dep_flat "${dep}")
    target_link_libraries(${target} ${_scope} keel::${dep_flat})
  endforeach()
  set(declared_deps ${KM_DEPENDS})
  foreach(dep ${KM_OPTIONAL_DEPENDS})
    string(REPLACE "/" "_" dep_flat "${dep}")
    if(TARGET keel::${dep_flat})
      target_link_libraries(${target} ${_scope} keel::${dep_flat})
    endif()
    list(APPEND declared_deps ${dep})
  endforeach()
  if(WIN32 AND KM_WINDOWS_LIBS)
    target_link_libraries(${target} ${_scope} ${KM_WINDOWS_LIBS})
  endif()
  if(APPLE AND KM_MACOS_FRAMEWORKS)
    foreach(fw ${KM_MACOS_FRAMEWORKS})
      target_link_libraries(${target} ${_scope} "-framework ${fw}")
    endforeach()
  endif()
  if(UNIX AND NOT APPLE AND KM_LINUX_LIBS)
    target_link_libraries(${target} ${_scope} ${KM_LINUX_LIBS})
  endif()

  keel_target_defaults(${target})

  set_property(GLOBAL APPEND PROPERTY KEEL_MODULES ${NAME})
  set_property(GLOBAL PROPERTY KEEL_MODULE_${flat}_DEPENDS "${declared_deps}")
  set_property(GLOBAL PROPERTY KEEL_MODULE_${flat}_BENCH_DEPENDS "${KM_BENCH_DEPENDS}")
  set_property(GLOBAL PROPERTY KEEL_MODULE_${flat}_DIR "${dir}")

  if(KEEL_BUILD_TESTS)
    file(GLOB tests CONFIGURE_DEPENDS "${dir}/tests/*_test.cpp")
    if(tests)
      keel_add_test(${target}_tests SOURCES ${tests} DEPENDS keel::${flat})
    endif()
  endif()
  # Benchmarks are created in keel_finalize() so that modules included before keel::bench get them too.
endfunction()

# keel_add_fuzzer(<name> SOURCES <file>... [DEPENDS <target>...])
# A libFuzzer executable (ADR-0016, docs/TESTING.md): the sources define LLVMFuzzerTestOneInput,
# the engine the main. Guarded builds include the RT guard so that assertions fire on the fuzzed
# paths. With clang-cl the engine is linked by name from the compiler's resource directory (the
# linker is not clang); elsewhere -fsanitize=fuzzer does it.
#
# Every fuzzer joins the aggregate target `keel_fuzzers`, which is what a fuzzers build builds.
# The whole build does not link in that configuration and is not meant to: a KEEL_BUILD_FUZZERS
# build instruments every target for coverage so the engine sees the framework's branches, and on
# Windows the `__sanitizer_cov_*` callbacks that instrumentation emits are defined by libFuzzer's
# own runtime alone (the ASan runtime's thunks only register them weakly), so an executable
# without that runtime does not link. `cmake --build ... --target keel_fuzzers` builds exactly the
# executables that have it; run the test suites from a preset of their own.
function(keel_add_fuzzer NAME)
  cmake_parse_arguments(KF "" "" "SOURCES;DEPENDS" ${ARGN})
  if(NOT TARGET keel_fuzzers)
    add_custom_target(keel_fuzzers COMMENT "the libFuzzer targets (run them with keel fuzz)")
  endif()
  add_executable(${NAME} ${KF_SOURCES} "$<$<CONFIG:Guarded>:${KEEL_GUARD_SOURCE}>")
  add_dependencies(keel_fuzzers ${NAME})
  target_link_libraries(${NAME} PRIVATE keel::base ${KF_DEPENDS})
  keel_target_defaults(${NAME})
  target_compile_definitions(${NAME} PRIVATE KEEL_FUZZER=1)
  if(KEEL_COMPILER_FRONTEND_MSVC)
    target_link_libraries(${NAME} PRIVATE
      "${KEEL_CLANG_RT_DIR}/clang_rt.fuzzer-x86_64.lib"
      "${KEEL_CLANG_RT_DIR}/clang_rt.fuzzer_interceptors-x86_64.lib")
  else()
    target_link_options(${NAME} PRIVATE -fsanitize=fuzzer)
  endif()
endfunction()

# keel_add_catch_tests(<module>)
# A Catch2 test executable keel_<module>_catch_tests from keel/<module>/tests/catch/*.cpp, used
# for suites ported from Substrate. Compiled with exceptions and RTTI (Catch2 needs them);
# the framework libraries it links stay exception-free. Guarded builds include the RT guard.
function(keel_add_catch_tests MODULE)
  if(NOT KEEL_BUILD_TESTS)
    return()
  endif()
  set(dir "${KEEL_ROOT}/keel/${MODULE}/tests/catch")
  file(GLOB sources CONFIGURE_DEPENDS "${dir}/*.cpp")
  if(NOT sources)
    return()
  endif()
  set(name keel_${MODULE}_catch_tests)
  add_executable(${name} ${sources} "$<$<CONFIG:Guarded>:${KEEL_GUARD_SOURCE}>")
  target_link_libraries(${name} PRIVATE Catch2::Catch2WithMain keel::testing keel::base keel::${MODULE})
  keel_target_defaults(${name} EXCEPTIONS)
  add_test(NAME ${name} COMMAND ${name})
  keel_test_timeout(timeout 900) # the same base as keel_add_test (cmake/keel_targets.cmake)
  set_tests_properties(${name} PROPERTIES TIMEOUT ${timeout})
endfunction()

# keel_finalize() — called once at the end of the top-level CMakeLists to write module metadata
# consumed by scripts/check_layering.py and to define the layering check as a test.
function(keel_finalize)
  get_property(modules GLOBAL PROPERTY KEEL_MODULES)
  set(manifest "")
  foreach(m ${modules})
    string(REPLACE "/" "_" flat "${m}")
    get_property(deps GLOBAL PROPERTY KEEL_MODULE_${flat}_DEPENDS)
    string(REPLACE ";" " " deps_str "${deps}")
    # Every line names the module's directory, relative to the repository, so the layering check reads
    # the sources that exist (devices/core, app and formats/standalone live outside keel/).
    get_property(mdir GLOBAL PROPERTY KEEL_MODULE_${flat}_DIR)
    file(RELATIVE_PATH mdir_rel "${KEEL_ROOT}" "${mdir}")
    string(APPEND manifest "${m} @ ${mdir_rel}: ${deps_str}\n")
    if(KEEL_BUILD_BENCHMARKS AND TARGET keel::bench)
      file(GLOB benches CONFIGURE_DEPENDS "${mdir}/bench/*_bench.cpp")
      if(benches)
        set(bench_deps keel::${flat})
        if(TARGET keel_rt)
          list(APPEND bench_deps keel::rt)
        endif()
        get_property(extra GLOBAL PROPERTY KEEL_MODULE_${flat}_BENCH_DEPENDS)
        foreach(dep ${extra})
          string(REPLACE "/" "_" dep_flat "${dep}")
          list(APPEND bench_deps keel::${dep_flat})
        endforeach()
        keel_add_bench(keel_${flat}_bench SOURCES ${benches} DEPENDS ${bench_deps})
      endif()
    endif()
  endforeach()
  file(WRITE "${CMAKE_BINARY_DIR}/keel_modules.txt" "${manifest}")

  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(KEEL_BUILD_TESTS AND Python3_Interpreter_FOUND)
    add_test(NAME keel_check_layering
      COMMAND ${Python3_EXECUTABLE} "${KEEL_ROOT}/scripts/check_layering.py"
              --root "${KEEL_ROOT}" --manifest "${CMAKE_BINARY_DIR}/keel_modules.txt")
    # The documents that describe the current state must not disclaim what the repository has.
    add_test(NAME keel_check_docs
      COMMAND ${Python3_EXECUTABLE} "${KEEL_ROOT}/scripts/check_docs.py" --root "${KEEL_ROOT}")
    add_test(NAME keel_check_docs_selftest
      COMMAND ${Python3_EXECUTABLE} "${KEEL_ROOT}/scripts/check_docs.py" --selftest)
    # The bill of materials is generated from the dependency manifests; a new dependency without a
    # regenerated sbom.cdx.json fails here rather than at somebody's security review.
    add_test(NAME keel_check_sbom
      COMMAND ${Python3_EXECUTABLE} "${KEEL_ROOT}/scripts/sbom.py" --root "${KEEL_ROOT}" --check)
  endif()
endfunction()
