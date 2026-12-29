# Compiler options, warning sets and build configurations shared by every Keel target - in the
# source tree, and in a product built against an installed SDK, which includes this same file
# (docs/SDK.md). See docs/CODING_STANDARD.md §1 and docs/adr/0013-build-system.md.
#
# Including it defines options, detects the toolchain and defines two commands; it changes nothing
# project-wide by itself. keel_configure_project() applies the project-wide settings and
# keel_target_defaults(<target>) the per-target ones.

include_guard(GLOBAL)

# ---------------------------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------------------------
option(KEEL_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)
# A throwaway configure that lists every deprecated Keel API a project still calls (docs/SDK.md §5).
# Defining KEEL_WARN_DEPRECATED by hand does not do this: a product builds with warnings as errors,
# so the compiler reports one file's deprecated calls and the build then stops at that file - a dozen
# files is a dozen cycles. The documented workflow ("define it to see your deprecations") and the real
# one were different jobs, which a product found by walking the migration on 2026-09-18.
option(KEEL_DEPRECATION_SURVEY "List every deprecated Keel API this project calls, without failing the build" OFF)
set(KEEL_SANITIZE "none" CACHE STRING
  "Sanitizer set: none, address, undefined, address+undefined, thread, realtime (Clang 20+)")
set(KEEL_X86_BASELINE "v2" CACHE STRING "x86-64 microarchitecture baseline: v2 (SSE4.2) or v3 (AVX2+FMA)")

# ---------------------------------------------------------------------------------------------
# Toolchain detection
# ---------------------------------------------------------------------------------------------

# The Clang runtime directory (clang-cl builds): sanitizer and fuzzer runtimes are linked by name
# from it, and its AddressSanitizer DLL must come first on PATH when a sanitized executable runs.
# It is this compiler's own - lib/clang/<major> since LLVM 16, the full version before it - because
# a runtime from another LLVM is the mismatch that kills a sanitized executable before its first line;
# only when neither exists is it the first one there, with a warning.
set(KEEL_CLANG_RT_DIR "")
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  get_filename_component(_keel_clang_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
  string(REGEX MATCH "^[0-9]+" _keel_clang_major "${CMAKE_CXX_COMPILER_VERSION}")
  foreach(_keel_clang_version IN ITEMS "${_keel_clang_major}" "${CMAKE_CXX_COMPILER_VERSION}")
    if(NOT KEEL_CLANG_RT_DIR AND _keel_clang_version
       AND IS_DIRECTORY "${_keel_clang_bin}/../lib/clang/${_keel_clang_version}/lib/windows")
      get_filename_component(KEEL_CLANG_RT_DIR "${_keel_clang_bin}/../lib/clang/${_keel_clang_version}/lib/windows" ABSOLUTE)
    endif()
  endforeach()
  if(NOT KEEL_CLANG_RT_DIR)
    file(GLOB _keel_clang_rt_dirs "${_keel_clang_bin}/../lib/clang/*/lib/windows")
    if(_keel_clang_rt_dirs)
      list(GET _keel_clang_rt_dirs 0 KEEL_CLANG_RT_DIR)
      get_filename_component(KEEL_CLANG_RT_DIR "${KEEL_CLANG_RT_DIR}" ABSOLUTE)
      message(WARNING "Keel: no Clang runtime directory for ${CMAKE_CXX_COMPILER_VERSION} beside ${CMAKE_CXX_COMPILER}; "
        "using ${KEEL_CLANG_RT_DIR}, which may belong to another LLVM")
    endif()
  endif()
endif()

# _keel_sanitizer_runtime_first_on_test_path(<dir>): the tests registered so far in the calling
# directory and every directory below it run with <dir> first on PATH. A sanitized clang-cl
# executable loads clang_rt.asan_dynamic-x86_64.dll from the first directory on PATH that has one,
# and inside a Visual Studio environment (scripts/win-env.cmd) that is Visual Studio's own copy,
# built from another LLVM: a test that loads it dies before its first line (High Wired Nerves,
# 2026-09-23: 66 of 91 entries). keel_configure_project() defers it to the end of the directory
# that called it. Not covered: a test added after that - by a call deferred later, or discovered
# when ctest runs (TEST_INCLUDE_FILES, as catch_discover_tests does) - and the second binary
# directory of a source directory added twice. Keel's tree has none of these.
function(_keel_sanitizer_runtime_first_on_test_path runtime_dir)
  set(pending "${CMAKE_CURRENT_SOURCE_DIR}")
  while(pending)
    list(POP_FRONT pending directory)
    get_property(tests DIRECTORY "${directory}" PROPERTY TESTS)
    if(tests)
      set_property(TEST ${tests} DIRECTORY "${directory}" APPEND PROPERTY
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${runtime_dir}")
    endif()
    get_property(children DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
    list(APPEND pending ${children})
  endwhile()
endfunction()

if(CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|amd64|x86_64|X86_64")
  set(KEEL_ARCH_X64 ON)
else()
  set(KEEL_ARCH_X64 OFF)
endif()

# clang-cl reports MSVC-compatible front end; KEEL_COMPILER_FRONTEND_MSVC covers both cl and clang-cl.
if(MSVC)
  set(KEEL_COMPILER_FRONTEND_MSVC ON)
else()
  set(KEEL_COMPILER_FRONTEND_MSVC OFF)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  set(KEEL_COMPILER_IS_CLANG ON)
else()
  set(KEEL_COMPILER_IS_CLANG OFF)
endif()
if(KEEL_COMPILER_IS_CLANG AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 20.0)
  set(KEEL_HAS_FUNCTION_EFFECTS ON)
else()
  set(KEEL_HAS_FUNCTION_EFFECTS OFF)
endif()

# ---------------------------------------------------------------------------------------------
# keel_configure_project() - the project-wide settings: the language level, symbol visibility,
# exceptions off, the configurations and the C runtime. The source tree calls it right after
# including this file; a product built against an installed SDK calls it after find_package(Keel).
# A macro, because every one of these has to land in the caller's scope. In a Windows clang-cl build
# with AddressSanitizer it also puts the compiler's sanitizer runtime first on the PATH of every test
# registered in the calling directory and below it (_keel_sanitizer_runtime_first_on_test_path).
# ---------------------------------------------------------------------------------------------
macro(keel_configure_project)
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CMAKE_CXX_EXTENSIONS OFF)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  set(CMAKE_CXX_VISIBILITY_PRESET hidden)
  set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
  set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

  if(WIN32 AND KEEL_SANITIZE MATCHES "address" AND KEEL_CLANG_RT_DIR)
    # The directory is bound now. A deferred call's arguments are otherwise read when it runs, in
    # the directory's own scope, where a value the caller set in a function would be gone.
    cmake_language(EVAL CODE
      "cmake_language(DEFER CALL _keel_sanitizer_runtime_first_on_test_path [==[${KEEL_CLANG_RT_DIR}]==])")
  endif()

  # CMake seeds MSVC flags with /EHsc; Keel builds without exceptions (ADR-0001), so remove it here
  # instead of overriding it on every target (which would warn D9025 on each compile).
  if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    string(STRIP "${CMAKE_CXX_FLAGS}" CMAKE_CXX_FLAGS)
  endif()

  # Configurations. "Guarded" is an optimised build with assertions enabled and the RT guard
  # compiled in (docs/REALTIME_SAFETY.md RS-8). It derives its flags from RelWithDebInfo minus
  # NDEBUG. A product built against an installed SDK gets exactly the configurations the SDK was
  # installed in: one without a matching SDK build cannot link, because KEEL_GUARDED changes inline
  # code and the runtime library differs (docs/SDK.md).
  get_property(_keel_configurations GLOBAL PROPERTY KEEL_SDK_CONFIGURATIONS)
  if(NOT _keel_configurations)
    set(_keel_configurations "Debug;Guarded;RelWithDebInfo;Release")
  endif()
  get_property(KEEL_IS_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
  if(KEEL_IS_MULTI_CONFIG)
    set(CMAKE_CONFIGURATION_TYPES "${_keel_configurations}" CACHE STRING "Keel configurations" FORCE)
  elseif(NOT CMAKE_BUILD_TYPE)
    if("Guarded" IN_LIST _keel_configurations)
      set(CMAKE_BUILD_TYPE Guarded CACHE STRING "Build type (Debug, Guarded, RelWithDebInfo, Release)" FORCE)
    else()
      list(GET _keel_configurations 0 _keel_first_configuration)
      set(CMAKE_BUILD_TYPE "${_keel_first_configuration}" CACHE STRING "Build type" FORCE)
    endif()
  endif()

  foreach(_keel_lang C CXX)
    set(_keel_flags "${CMAKE_${_keel_lang}_FLAGS_RELWITHDEBINFO}")
    string(REPLACE "-DNDEBUG" "" _keel_flags "${_keel_flags}")
    string(REPLACE "/DNDEBUG" "" _keel_flags "${_keel_flags}")
    string(STRIP "${_keel_flags}" _keel_flags)
    set(CMAKE_${_keel_lang}_FLAGS_GUARDED "${_keel_flags}" CACHE STRING "Flags used by the ${_keel_lang} compiler for Guarded builds" FORCE)
  endforeach()
  foreach(_keel_kind EXE SHARED MODULE STATIC)
    set(CMAKE_${_keel_kind}_LINKER_FLAGS_GUARDED "${CMAKE_${_keel_kind}_LINKER_FLAGS_RELWITHDEBINFO}" CACHE STRING "" FORCE)
  endforeach()
  set(CMAKE_MAP_IMPORTED_CONFIG_GUARDED "Guarded;RelWithDebInfo;Release;")

  # The C runtime every artifact links. Static, because a shipped .clap or .vst3 is dropped into a
  # folder by hand: a bundle linking the dynamic CRT needs the Visual C++ redistributable on the
  # machine, and a host whose LoadLibrary fails usually just does not list the plugin, which is the
  # worst shape a defect can take. A preset that wants the dynamic CRT sets this itself; the fuzz
  # preset already sets it explicitly because libFuzzer's engine is built against the static one.
  # Against an installed SDK the runtime is the SDK's: its libraries were compiled with it.
  if(MSVC OR KEEL_COMPILER_FRONTEND_MSVC)
    get_property(_keel_sdk_runtime GLOBAL PROPERTY KEEL_SDK_MSVC_RUNTIME_LIBRARY)
    if(_keel_sdk_runtime)
      if(DEFINED CMAKE_MSVC_RUNTIME_LIBRARY AND NOT CMAKE_MSVC_RUNTIME_LIBRARY STREQUAL _keel_sdk_runtime)
        message(WARNING "Keel: CMAKE_MSVC_RUNTIME_LIBRARY is '${CMAKE_MSVC_RUNTIME_LIBRARY}', but the installed SDK was built with '${_keel_sdk_runtime}'; this project uses the SDK's (docs/SDK.md)")
      endif()
      set(CMAKE_MSVC_RUNTIME_LIBRARY "${_keel_sdk_runtime}")
    elseif(NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
      set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>" CACHE STRING "MSVC runtime library")
    endif()
  endif()
endmacro()

# ---------------------------------------------------------------------------------------------
# keel_target_defaults(<target>) applies the language, warning, exception and sanitizer settings.
# ---------------------------------------------------------------------------------------------
function(keel_target_defaults target)
  cmake_parse_arguments(KD "EXCEPTIONS" "" "" ${ARGN})
  get_target_property(_type ${target} TYPE)
  if(_type STREQUAL "INTERFACE_LIBRARY")
    return()
  endif()

  target_compile_features(${target} PUBLIC cxx_std_20)
  target_compile_definitions(${target} PRIVATE $<$<CONFIG:Guarded>:KEEL_GUARDED=1>)

  # A target built against an installed SDK links Keel's prebuilt libraries, so its runtime library
  # and its configuration have to be theirs. Set per target rather than trusted to the project, so
  # that a product which never called keel_configure_project() still gets it right; and a
  # configuration the SDK has no build for is refused at compile time (keel/base/platform.hpp)
  # rather than left to fail at link time or, worse, to link.
  get_property(_keel_sdk GLOBAL PROPERTY KEEL_SDK_INSTALLED)
  # Keel's own targets see KEEL_DEPRECATED as [[deprecated]], so with warnings as errors the framework cannot call
  # what it deprecates. A product built against the installed SDK does not, so a deprecation never breaks its
  # build within a minor version (docs/SDK.md §5); it may define KEEL_WARN_DEPRECATED itself to see them.
  if(NOT _keel_sdk OR KEEL_DEPRECATION_SURVEY)
    target_compile_definitions(${target} PRIVATE KEEL_WARN_DEPRECATED=1)
  endif()
  if(_keel_sdk)
    get_property(_keel_runtime GLOBAL PROPERTY KEEL_SDK_MSVC_RUNTIME_LIBRARY)
    if(_keel_runtime)
      set_target_properties(${target} PROPERTIES MSVC_RUNTIME_LIBRARY "${_keel_runtime}")
    endif()
    get_property(_keel_configurations GLOBAL PROPERTY KEEL_SDK_CONFIGURATIONS)
    set(_keel_supported "")
    foreach(_keel_configuration IN LISTS _keel_configurations)
      string(TOUPPER "${_keel_configuration}" _keel_upper)
      set_target_properties(${target} PROPERTIES MAP_IMPORTED_CONFIG_${_keel_upper} "${_keel_configuration}")
      list(APPEND _keel_supported "${_keel_configuration}")
    endforeach()
    if("Release" IN_LIST _keel_configurations)
      # Same flags as far as the libraries can tell: NDEBUG, no KEEL_GUARDED, the same runtime.
      set_target_properties(${target} PROPERTIES MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release MAP_IMPORTED_CONFIG_MINSIZEREL Release)
      list(APPEND _keel_supported RelWithDebInfo MinSizeRel)
    endif()
    list(JOIN _keel_supported "," _keel_supported_list)
    target_compile_definitions(${target} PRIVATE "$<$<NOT:$<CONFIG:${_keel_supported_list}>>:KEEL_SDK_UNSUPPORTED_CONFIGURATION=1>")
  endif()

  if(KEEL_COMPILER_FRONTEND_MSVC)
    target_compile_options(${target} PRIVATE
      /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor /Zc:inline /utf-8
      /wd4324   # structure padded due to alignment specifier: intentional in cache-line aligned types
    )
    if(KD_EXCEPTIONS)
      # Test executables built on Catch2 need exceptions and RTTI; libraries never do (ADR-0001).
      target_compile_options(${target} PRIVATE /EHsc /GR)
    else()
      target_compile_options(${target} PRIVATE /EHs-c- /GR-)
      target_compile_definitions(${target} PRIVATE _HAS_EXCEPTIONS=0)
    endif()
    target_compile_definitions(${target} PRIVATE
      NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
      $<$<CONFIG:Guarded>:_ITERATOR_DEBUG_LEVEL=0>
    )
    if(KEEL_WARNINGS_AS_ERRORS)
      # In a survey build the deprecation warnings have to be reachable without ending the build.
      # clang-cl can demote exactly that one diagnostic and keeps every other warning fatal; MSVC has
      # no "warn but do not error" for a single warning under /WX - only disable or error - so there
      # the survey gives up warnings-as-errors for the target. That is acceptable in a throwaway
      # survey tree and would not be acceptable silently, so it is stated here and in docs/SDK.md.
      if(KEEL_DEPRECATION_SURVEY AND NOT KEEL_COMPILER_IS_CLANG)
        message(STATUS "Keel: KEEL_DEPRECATION_SURVEY drops /WX for ${target} (MSVC cannot demote one warning under /WX)")
      else()
        target_compile_options(${target} PRIVATE /WX)
      endif()
      if(KEEL_DEPRECATION_SURVEY AND KEEL_COMPILER_IS_CLANG)
        target_compile_options(${target} PRIVATE -Wno-error=deprecated-declarations)
      endif()
    endif()
    if(KEEL_ARCH_X64 AND KEEL_X86_BASELINE STREQUAL "v3")
      target_compile_options(${target} PRIVATE /arch:AVX2)
      target_compile_definitions(${target} PRIVATE KEEL_SIMD_BASELINE_AVX2=1)
    endif()
    # No -fdenormal-fp-math=preserve-sign: it lets Clang assume denormals never occur and delete
    # the explicit software flushes in dsp (docs/REALTIME_SAFETY.md RS-11); the runtime
    # DenormalGuard is the mechanism, the compiler assumption is not.
    if(KEEL_COMPILER_IS_CLANG)
      # clang-cl contracts multiply-adds by default (-ffp-contract=on); the GNU-frontend branch
      # below says off, and the grain kernels' sparse edition must match the lanes bit for bit.
      target_compile_options(${target} PRIVATE -Wno-unused-command-line-argument /clang:-ffp-contract=off)
      if(KEEL_ARCH_X64 AND NOT KEEL_X86_BASELINE STREQUAL "v3")
        target_compile_options(${target} PRIVATE -march=x86-64-v2)
      endif()
      # -Wfunction-effects is not in /W4 (clang-cl 22.1.8's /Wall has it), so it is named here. The
      # second flag enforces RS-7's noexcept on every definition that carries KEEL_RT; not on a
      # declaration alone or an annotated function-pointer type. Measured with clang-cl 22.1.8, NOT
      # VERIFIED on Clang 20 (docs/REALTIME_SAFETY.md RS-7).
      if(KEEL_HAS_FUNCTION_EFFECTS)
        target_compile_options(${target} PRIVATE -Wfunction-effects -Wperf-constraint-implies-noexcept)
      endif()
    endif()
  else()
    target_compile_options(${target} PRIVATE
      -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor
      -Wold-style-cast -Wcast-align -Wunused -Woverloaded-virtual -Wnull-dereference
      -Wdouble-promotion -Wimplicit-fallthrough
      -fno-math-errno -ffp-contract=off
      $<$<CONFIG:Debug,Guarded>:-fno-omit-frame-pointer>
    )
    # GCC's -Wnull-dereference is worked out after inlining, so what it says depends on the
    # optimiser: GCC 13 at -O2 reports a "potential" null after an emptiness check, through trivial
    # getters, and inside libstdc++'s own <variant>, <vector> and <string> (KR-05, 2026-12-14: 50
    # reports, none a null that can happen). Clang's is decided from the source and stays on.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
      target_compile_options(${target} PRIVATE -Wno-null-dereference)
    endif()
    if(NOT KD_EXCEPTIONS)
      target_compile_options(${target} PRIVATE -fno-exceptions -fno-rtti)
    endif()
    if(KEEL_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE -Werror)
      # GCC and Clang both demote a single diagnostic, so a survey keeps every other warning fatal.
      if(KEEL_DEPRECATION_SURVEY)
        target_compile_options(${target} PRIVATE -Wno-error=deprecated-declarations)
      endif()
    endif()
    if(KEEL_ARCH_X64)
      if(KEEL_X86_BASELINE STREQUAL "v3")
        target_compile_options(${target} PRIVATE -march=x86-64-v3)
        target_compile_definitions(${target} PRIVATE KEEL_SIMD_BASELINE_AVX2=1)
      else()
        target_compile_options(${target} PRIVATE -march=x86-64-v2)
      endif()
    endif()
    if(KEEL_HAS_FUNCTION_EFFECTS)
      target_compile_options(${target} PRIVATE -Wfunction-effects -Wperf-constraint-implies-noexcept)
    endif()
  endif()

  # Sanitizers
  if(NOT KEEL_SANITIZE STREQUAL "none")
    if(KEEL_COMPILER_FRONTEND_MSVC AND NOT KEEL_COMPILER_IS_CLANG)
      if(KEEL_SANITIZE MATCHES "address")
        target_compile_options(${target} PRIVATE /fsanitize=address)
      else()
        message(WARNING "MSVC supports only KEEL_SANITIZE=address; '${KEEL_SANITIZE}' ignored for ${target}")
      endif()
    elseif(KEEL_COMPILER_FRONTEND_MSVC)
      # clang-cl: the compiler instruments; the linker is lld-link, which takes no -fsanitize, so
      # the runtime is linked by name from the compiler's resource directory (docs/TESTING.md).
      if(NOT KEEL_SANITIZE STREQUAL "address")
        message(WARNING "clang-cl supports only KEEL_SANITIZE=address here; '${KEEL_SANITIZE}' ignored for ${target}")
      else()
        target_compile_options(${target} PRIVATE -fsanitize=address /Oy-)
        # The prebuilt runtimes were compiled without the STL's container annotations; ours must
        # match or lld-link refuses the mix (detect_mismatch annotate_string / annotate_vector).
        target_compile_definitions(${target} PRIVATE _DISABLE_STRING_ANNOTATION _DISABLE_VECTOR_ANNOTATION)
        if(KEEL_CLANG_RT_DIR)
          # The runtime DLL is the same for both CRTs; the thunk matches the CRT (libFuzzer's
          # engine is built against the static CRT, so the fuzz preset uses MultiThreaded).
          if(CMAKE_MSVC_RUNTIME_LIBRARY MATCHES "DLL" OR NOT CMAKE_MSVC_RUNTIME_LIBRARY)
            set(_thunk clang_rt.asan_dynamic_runtime_thunk-x86_64.lib)
          else()
            set(_thunk clang_rt.asan_static_runtime_thunk-x86_64.lib)
          endif()
          target_link_libraries(${target} PRIVATE
            "${KEEL_CLANG_RT_DIR}/clang_rt.asan_dynamic-x86_64.lib"
            "${KEEL_CLANG_RT_DIR}/${_thunk}")
        endif()
      endif()
    else()
      set(_san "")
      if(KEEL_SANITIZE STREQUAL "address")
        set(_san "address")
      elseif(KEEL_SANITIZE STREQUAL "undefined")
        set(_san "undefined")
      elseif(KEEL_SANITIZE STREQUAL "address+undefined")
        set(_san "address,undefined")
      elseif(KEEL_SANITIZE STREQUAL "thread")
        set(_san "thread")
      elseif(KEEL_SANITIZE STREQUAL "realtime")
        set(_san "realtime")
      else()
        message(FATAL_ERROR "Unknown KEEL_SANITIZE value '${KEEL_SANITIZE}'")
      endif()
      target_compile_options(${target} PRIVATE -fsanitize=${_san} -fno-omit-frame-pointer)
      target_link_options(${target} PRIVATE -fsanitize=${_san})
    endif()
  endif()
  # Fuzzing (ADR-0016): every target of a KEEL_BUILD_FUZZERS build carries libFuzzer's coverage
  # instrumentation, so the engine sees the framework's branches, not only the target's.
  if(KEEL_BUILD_FUZZERS AND KEEL_COMPILER_IS_CLANG)
    target_compile_options(${target} PRIVATE -fsanitize=fuzzer-no-link)
  endif()
endfunction()
