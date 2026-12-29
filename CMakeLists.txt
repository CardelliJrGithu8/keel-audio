cmake_minimum_required(VERSION 3.28)

# ---- Keel's version has one source ---------------------------------------------------------------
# keel/base/platform.hpp is it. That header is what every binary compiles in and what
# keel::presets stamps into every saved preset (frameworkVersion), so a number kept anywhere else
# is a copy that can disagree with what a user's files actually record. The package version, the
# SDK's VERSION file and the `find_package(Keel <major.minor>)` that `keel new` scaffolds are all
# derived from it here. To release a new version, edit the three macros in that header and nothing
# else. version_test.cpp, in keel_base_tests, checks that this parse and those macros agree.
set(_keel_version_header "${CMAKE_CURRENT_SOURCE_DIR}/keel/base/include/keel/base/platform.hpp")
foreach(_part MAJOR MINOR PATCH)
  file(STRINGS "${_keel_version_header}" _keel_version_line REGEX "^#define[ \t]+KEEL_VERSION_${_part}[ \t]+[0-9]+[ \t]*$")
  if(NOT _keel_version_line)
    message(FATAL_ERROR "Keel: ${_keel_version_header} has no line of the form "
      "'#define KEEL_VERSION_${_part} <number>'. Keel's version is read from that header, and the line has to "
      "be exactly that: one plain integer, nothing after it, not even a comment")
  endif()
  list(LENGTH _keel_version_line _keel_version_count)
  if(NOT _keel_version_count EQUAL 1)
    message(FATAL_ERROR "Keel: ${_keel_version_count} definitions of KEEL_VERSION_${_part} in ${_keel_version_header}; "
      "exactly one is the version")
  endif()
  string(REGEX REPLACE "^#define[ \t]+KEEL_VERSION_${_part}[ \t]+([0-9]+)[ \t]*$" "\\1" _keel_version_${_part} "${_keel_version_line}")
endforeach()
set(KEEL_VERSION "${_keel_version_MAJOR}.${_keel_version_MINOR}.${_keel_version_PATCH}")
foreach(_leftover _keel_version_header _keel_version_line _keel_version_count
                  _keel_version_MAJOR _keel_version_MINOR _keel_version_PATCH)
  unset(${_leftover})
endforeach()
unset(_leftover)

project(keel VERSION ${KEEL_VERSION} LANGUAGES C CXX)

# Keel has no C++20 modules: nothing is scanned for them. The scan is a pass over every source on
# every build, and its dyndep step is where Ninja 1.12 asserts once a build tree's state is off.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

set(KEEL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
list(APPEND CMAKE_MODULE_PATH "${KEEL_ROOT}/cmake")

option(KEEL_BUILD_TESTS "Build unit and conformance tests" ON)
option(KEEL_BUILD_BENCHMARKS "Build benchmarks" ON)
option(KEEL_BUILD_FUZZERS "Build the libFuzzer targets under tests/fuzz (Clang only; docs/TESTING.md)" OFF)
# The parts of the tree an SDK build leaves out (docs/SDK.md). The framework's own modules, the format
# adapters, the app shell and the helpers a product uses are always built; these are not.
option(KEEL_BUILD_EXAMPLES "Build the example products, their bundles, apps and adapter tests" ON)
option(KEEL_BUILD_TOOLS "Build keel-render and the keel CLI tests" ON)
option(KEEL_BUILD_PRODUCTS "Build the products scaffolded under products/" ON)
option(KEEL_INSTALL "Generate the install rules and the Keel CMake package (docs/SDK.md)" ON)
if(WIN32 OR APPLE)
  set(_keel_ui_default ON)
else()
  set(_keel_ui_default OFF) # Linux windowing and GPU backends arrive with ROADMAP M14
endif()
option(KEEL_BUILD_UI "Build the Surface ring (keel/ui/*) and editors" ${_keel_ui_default})

include(keel_options)
keel_configure_project()
include(keel_module)
include(keel_simd)
include(keel_third_party)
include(keel_resources)
include(keel_render_models)
include(keel_installer)

# Files the product helpers compile into a product's own targets. An installed SDK sets the same
# properties to its own copies (cmake/KeelConfig.cmake.in), so one set of helpers serves both.
set_property(GLOBAL PROPERTY KEEL_SDK_CLAP_ENTRY_TEMPLATE "${KEEL_ROOT}/formats/clap/entry.cpp.in")
set_property(GLOBAL PROPERTY KEEL_SDK_VST3_ENTRY_TEMPLATE "${KEEL_ROOT}/formats/vst3/entry.cpp.in")
set_property(GLOBAL PROPERTY KEEL_SDK_VST3_INFO_SOURCE "${KEEL_ROOT}/tools/vst3/module_info.cpp")
set_property(GLOBAL PROPERTY KEEL_SDK_EXPORTS_CHECK "${KEEL_ROOT}/tools/exports/check_exports.py")
set_property(GLOBAL PROPERTY KEEL_SDK_APP_MAIN_TEMPLATE "${KEEL_ROOT}/app/main.cpp.in")
set_property(GLOBAL PROPERTY KEEL_SDK_CLI "${KEEL_ROOT}/tools/keel/keel.py")
set_property(GLOBAL PROPERTY KEEL_SDK_RENDER_SOURCE_DIR "${KEEL_ROOT}/tools/render")
set_property(GLOBAL PROPERTY KEEL_SDK_INSTALLER_SOURCE_DIR "${KEEL_ROOT}/tools/installer/src")
set_property(GLOBAL PROPERTY KEEL_SDK_CLI_DEPENDS "${KEEL_ROOT}/tools/keel/keelcli/cmd_embed.py;${KEEL_ROOT}/tools/keel/keelcli/common.py")

if(KEEL_BUILD_TESTS)
  # Headless builds do not discover Python through font embedding. Find it before the
  # format/tool subdirectories register their Python-driven tests, including metadata checks.
  find_package(Python3 COMPONENTS Interpreter QUIET)
  enable_testing()
endif()

# Modules in dependency order (Ring 0 upwards). Each module.cmake declares its own dependencies;
# scripts/check_layering.py verifies that includes match the declarations.
include("${KEEL_ROOT}/keel/base/module.cmake")
include("${KEEL_ROOT}/keel/testing/module.cmake")
include("${KEEL_ROOT}/keel/bench/module.cmake")
include("${KEEL_ROOT}/keel/rt/module.cmake")
include("${KEEL_ROOT}/keel/simd/module.cmake")
include("${KEEL_ROOT}/keel/audio/module.cmake")
include("${KEEL_ROOT}/keel/audiofile/module.cmake")
include("${KEEL_ROOT}/keel/events/module.cmake")
include("${KEEL_ROOT}/keel/dsp/module.cmake")
include("${KEEL_ROOT}/keel/state/module.cmake")
include("${KEEL_ROOT}/keel/params/module.cmake")
include("${KEEL_ROOT}/keel/mod/module.cmake")
include("${KEEL_ROOT}/keel/processor/module.cmake")
include("${KEEL_ROOT}/keel/render/module.cmake")
include("${KEEL_ROOT}/keel/presets/module.cmake")
include("${KEEL_ROOT}/keel/graph/module.cmake")
include("${KEEL_ROOT}/keel/voices/module.cmake")
include("${KEEL_ROOT}/keel/sampler/module.cmake")
include("${KEEL_ROOT}/keel/spectral/module.cmake")
include("${KEEL_ROOT}/keel/grains/module.cmake")
include("${KEEL_ROOT}/keel/conv/module.cmake")
include("${KEEL_ROOT}/keel/image/module.cmake")
if(KEEL_BUILD_UI)
  include("${KEEL_ROOT}/keel/ui/paint/module.cmake")
  include("${KEEL_ROOT}/keel/ui/text/module.cmake")
  include("${KEEL_ROOT}/keel/ui/core/module.cmake")
  include("${KEEL_ROOT}/keel/ui/gpu/module.cmake")
  include("${KEEL_ROOT}/keel/ui/widgets/module.cmake")
  include("${KEEL_ROOT}/keel/ui/bind/module.cmake")
  include("${KEEL_ROOT}/keel/ui/hotreload/module.cmake")
  include("${KEEL_ROOT}/keel/ui/platform/module.cmake")
endif()

# Edge ring: devices (backends inside, selected per platform), then adapters and the app shell.
include("${KEEL_ROOT}/devices/core/module.cmake")

if(KEEL_BUILD_EXAMPLES)
  add_subdirectory(examples)
endif()
add_subdirectory(formats)
add_subdirectory(app)
# Products scaffolded by `keel new` (docs/TOOLING.md): every products/<name>/CMakeLists.txt.
if(KEEL_BUILD_PRODUCTS)
  file(GLOB _keel_products RELATIVE "${KEEL_ROOT}" CONFIGURE_DEPENDS "${KEEL_ROOT}/products/*/CMakeLists.txt")
  foreach(_keel_product IN LISTS _keel_products)
    get_filename_component(_keel_product_dir "${_keel_product}" DIRECTORY)
    add_subdirectory("${_keel_product_dir}")
  endforeach()
endif()

# The tools last: keel-render links every product model registered above, and hosts the examples.
if(KEEL_BUILD_TOOLS)
  add_subdirectory(tools)
endif()

if(KEEL_BUILD_TESTS)
  add_subdirectory(tests)
endif()

keel_finalize()

# The install rules and the CMake package a product finds with find_package(Keel) (docs/SDK.md).
if(KEEL_INSTALL)
  include(keel_install)
endif()
