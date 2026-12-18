# Cross-module conformance and integration tests. Unit tests live next to each module.

keel_add_test(keel_rt_guard_conformance
  SOURCES conformance/rt_guard/rt_guard_conformance_test.cpp
  DEPENDS keel::base)

# The processor template over the reference gain models, the renderer's example models and
# graph::PlanModel, and over the example products when they are built (KEEL_BUILD_EXAMPLES).
set(_keel_processor_conformance_sources
  conformance/processor/processor_conformance_test.cpp
  conformance/processor/render_models_conformance_test.cpp
  conformance/processor/plan_model_conformance_test.cpp
  conformance/processor/sidechain_conformance_test.cpp)
set(_keel_processor_conformance_depends keel::processor keel::render keel::graph keel::rt)
if(KEEL_BUILD_EXAMPLES)
  list(APPEND _keel_processor_conformance_sources conformance/processor/example_models_conformance_test.cpp)
  list(APPEND _keel_processor_conformance_depends keel::example_reference_chain keel::example_granular_sketch
    keel::example_spectral_freeze keel::example_poly_synth)
endif()
keel_add_test(keel_processor_conformance
  SOURCES ${_keel_processor_conformance_sources}
  DEPENDS ${_keel_processor_conformance_depends})

keel_add_test(keel_dsp_unit_conformance
  SOURCES conformance/dsp/dsp_unit_conformance_test.cpp conformance/dsp/dsp_unit_conformance_more_test.cpp
          conformance/dsp/dsp_liveness_test.cpp
  DEPENDS keel::dsp keel::simd keel::rt)
# The envelope and voice lane kernels the fixtures step, compiled once per instruction-set target
# (docs/adr/0004) as a product compiles them.
keel_add_simd_kernels(keel_dsp_unit_conformance
  SOURCES conformance/dsp/kernels/lane_kernels.cpp
  DEPENDS keel::base keel::simd keel::dsp)

keel_add_test(keel_graph_node_conformance
  SOURCES conformance/graph/node_conformance_test.cpp
  DEPENDS keel::graph keel::rt)

# keel_embed_resources with more files than a Windows command line holds (cmake/keel_resources.cmake
# says what that did): tiny files in a folder whose name has a space, added until their quoted paths
# reach twice cmd.exe's 8,191-character line, however short this build tree's path is. Each is
# written once. One more, token.txt, is new at every configure and the test must find this
# configure's token in the table: a silent failure keeps the table an earlier configure made, which
# in a tree that built it before is otherwise a correct table and a green test. So this one table
# is regenerated at every configure, on purpose.
if(NOT Python3_EXECUTABLE)
  find_package(Python3 COMPONENTS Interpreter QUIET)
endif()
if(Python3_EXECUTABLE)
  set(_keel_embed_many_files "")
  set(_keel_embed_many_count 0)
  set(_keel_embed_many_characters 0)
  while(_keel_embed_many_characters LESS 16383)
    math(EXPR _keel_embed_many_count "${_keel_embed_many_count} + 1")
    set(_keel_embed_many_file "${CMAKE_CURRENT_BINARY_DIR}/embed many files/resource ${_keel_embed_many_count}.txt")
    if(NOT EXISTS "${_keel_embed_many_file}")
      file(WRITE "${_keel_embed_many_file}" "${_keel_embed_many_count}")
    endif()
    list(APPEND _keel_embed_many_files "${_keel_embed_many_file}")
    string(LENGTH "${_keel_embed_many_file}" _keel_embed_many_length)
    math(EXPR _keel_embed_many_characters "${_keel_embed_many_characters} + ${_keel_embed_many_length} + 3") # quotes, space
  endwhile()
  string(RANDOM LENGTH 16 ALPHABET "0123456789abcdef" _keel_embed_many_token)
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/embed many files/token.txt" "${_keel_embed_many_token}")
  list(APPEND _keel_embed_many_files "${CMAKE_CURRENT_BINARY_DIR}/embed many files/token.txt")
  keel_add_test(keel_embed_resources_conformance
    SOURCES conformance/tooling/embed_resources_test.cpp)
  keel_embed_resources(keel_embed_resources_conformance NAME embed_many FILES ${_keel_embed_many_files})
  target_compile_definitions(keel_embed_resources_conformance PRIVATE
    KEEL_EMBED_MANY_COUNT=${_keel_embed_many_count} KEEL_EMBED_MANY_CHARACTERS=${_keel_embed_many_characters}
    KEEL_EMBED_MANY_TOKEN="${_keel_embed_many_token}")
endif()

# The static realtime layer's canary (docs/REALTIME_SAFETY.md L2, docs/TESTING.md): clang-cl checks
# function_effects/canary.cpp with -Xclang -verify, so the test fails unless every row's
# -Wfunction-effects or -Wperf-constraint-implies-noexcept error appears and nothing else does. The flags are the ones keel_target_defaults
# gives a Keel target, read from a target that received them, so a flag lost from
# cmake/keel_options.cmake fails here too. CMake adds the language level from CMAKE_CXX_STANDARD,
# not through COMPILE_OPTIONS, so it is passed explicitly: without it clang-cl compiles C++14 and
# every row is wrong. It is a syntax-only compile (/Zs) and builds nothing.
#
# Registered only where it was run: clang-cl 22 or later (22.1.8 on 2026-09-24), because the
# expected texts are that compiler's wording, and Clang 20's differs for some rows; with warnings as
# errors, because the rows are errors only under /WX. The AddressSanitizer and fuzz presets add
# -fsanitize flags to the same compile and were run with it on 2026-09-24.
#
# What it cannot see: KEEL_HAS_FUNCTION_EFFECTS turning OFF on clang-cl (cmake/keel_options.cmake sets it
# from the compiler version). The flags and this test's registration both require it, so a misfire
# removes them together and nothing turns red. The command is fixed at configure time: a
# tree configured before a change to the flags runs the old flags until it is reconfigured (a build
# reconfigures it).
if(KEEL_COMPILER_FRONTEND_MSVC AND KEEL_COMPILER_IS_CLANG AND KEEL_HAS_FUNCTION_EFFECTS
   AND KEEL_WARNINGS_AS_ERRORS AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 22.0)
  add_library(keel_function_effects_canary_flags OBJECT EXCLUDE_FROM_ALL function_effects/flags_carrier.cpp)
  target_link_libraries(keel_function_effects_canary_flags PRIVATE keel::base keel::rt)
  keel_target_defaults(keel_function_effects_canary_flags)
  set(_keel_canary_target keel_function_effects_canary_flags)
  set(_keel_canary_definitions
    "$<FILTER:$<TARGET_PROPERTY:${_keel_canary_target},COMPILE_DEFINITIONS>,EXCLUDE,^$>")
  set(_keel_canary_includes "$<TARGET_PROPERTY:${_keel_canary_target},INCLUDE_DIRECTORIES>")
  # The project's flags and the configuration's (NDEBUG in Release), as a compile of the target gets them.
  separate_arguments(_keel_canary_flags WINDOWS_COMMAND "${CMAKE_CXX_FLAGS}")
  set(_keel_canary_configurations ${CMAKE_CONFIGURATION_TYPES} ${CMAKE_BUILD_TYPE})
  list(REMOVE_DUPLICATES _keel_canary_configurations)
  set(_keel_canary_configuration_flags "")
  foreach(_keel_canary_configuration IN LISTS _keel_canary_configurations)
    string(TOUPPER "${_keel_canary_configuration}" _keel_canary_upper)
    separate_arguments(_keel_canary_one WINDOWS_COMMAND "${CMAKE_CXX_FLAGS_${_keel_canary_upper}}")
    list(JOIN _keel_canary_one "$<SEMICOLON>" _keel_canary_one)
    string(APPEND _keel_canary_configuration_flags "$<$<CONFIG:${_keel_canary_configuration}>:${_keel_canary_one}>")
  endforeach()
  add_test(NAME keel_function_effects_canary
    COMMAND "${CMAKE_CXX_COMPILER}" /nologo ${_keel_canary_flags} "${_keel_canary_configuration_flags}"
      ${CMAKE_CXX20_STANDARD_COMPILE_OPTION}
      "$<TARGET_PROPERTY:${_keel_canary_target},COMPILE_OPTIONS>"
      "$<$<BOOL:${_keel_canary_definitions}>:/D$<JOIN:${_keel_canary_definitions},;/D>>"
      "$<$<BOOL:${_keel_canary_includes}>:/I$<JOIN:${_keel_canary_includes},;/I>>"
      -Xclang -verify -Xclang -verify-ignore-unexpected=note /Zs
      "${CMAKE_CURRENT_SOURCE_DIR}/function_effects/canary.cpp"
    COMMAND_EXPAND_LISTS)
  set_tests_properties(keel_function_effects_canary PROPERTIES TIMEOUT 120)
endif()

add_subdirectory(fuzz)
