# Install rules and the Keel CMake package (docs/SDK.md, docs/adr/0024-installed-sdk.md).
#
# An installed SDK is laid out as:
#   include/                     every module's public headers (the targets' header file sets)
#   include/keel-third-party/    the two plug-in ABIs a bundle's entry point compiles against
#   lib/<Config>/                the static libraries, one directory per installed configuration
#   lib/cmake/Keel/              KeelConfig.cmake, its version file, the exported targets, and the
#                                product helpers - the same files this tree uses - with their templates
#   share/keel/src/              the sources compiled into a product's own executables
#   share/keel/tools/keel/       the keel command line (keel new --external, keel embed)
#   share/keel/                  LICENSE, NOTICES.md, sbom.cdx.json, the third-party licence texts, VERSION
#
# Configurations install into one prefix side by side: `cmake --install <build> --config Guarded`,
# then `--config Release`. Nothing installed names a path in the source or the build tree, which
# `scripts/sdk_audit.py` checks (the keel_check_install test here, and the SDK leg).

include_guard(GLOBAL)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(KEEL_INSTALL_CMAKEDIR "${CMAKE_INSTALL_LIBDIR}/cmake/Keel")
set(KEEL_SDK_DATADIR "${CMAKE_INSTALL_DATADIR}/keel")

# ---- the libraries and their headers ------------------------------------------------------------
# Headers go to include/ literally rather than to CMAKE_INSTALL_INCLUDEDIR, because the two plug-in
# ABI targets name include/keel-third-party/... in their install interface (cmake/keel_third_party.cmake).
get_property(_keel_sdk_targets GLOBAL PROPERTY KEEL_SDK_TARGETS)
install(TARGETS ${_keel_sdk_targets}
  EXPORT KeelTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}/$<CONFIG>"
  LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/$<CONFIG>"
  RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}/$<CONFIG>"
  FILE_SET HEADERS DESTINATION include
  FILE_SET fragments DESTINATION include)
install(EXPORT KeelTargets NAMESPACE keel:: DESTINATION "${KEEL_INSTALL_CMAKEDIR}" FILE KeelTargets.cmake)

install(DIRECTORY "${KEEL_ROOT}/third_party/clap/include/clap"
  DESTINATION include/keel-third-party/clap)
install(DIRECTORY "${KEEL_ROOT}/third_party/vst3/pluginterfaces"
  DESTINATION include/keel-third-party/vst3
  FILES_MATCHING PATTERN "*.h")

# ---- the product helpers and what they compile in -----------------------------------------------
install(FILES
  "${KEEL_ROOT}/cmake/keel_options.cmake"
  "${KEEL_ROOT}/cmake/keel_targets.cmake"
  "${KEEL_ROOT}/cmake/keel_simd.cmake"
  "${KEEL_ROOT}/cmake/keel_resources.cmake"
  "${KEEL_ROOT}/cmake/keel_render_models.cmake"
  "${KEEL_ROOT}/cmake/keel_installer.cmake"
  "${KEEL_ROOT}/app/keel_app.cmake"
  DESTINATION "${KEEL_INSTALL_CMAKEDIR}")
install(FILES "${KEEL_ROOT}/formats/clap/keel_plugin.cmake" DESTINATION "${KEEL_INSTALL_CMAKEDIR}" RENAME keel_clap_plugin.cmake)
install(FILES "${KEEL_ROOT}/formats/vst3/keel_plugin.cmake" DESTINATION "${KEEL_INSTALL_CMAKEDIR}" RENAME keel_vst3_plugin.cmake)
install(FILES "${KEEL_ROOT}/formats/clap/entry.cpp.in" DESTINATION "${KEEL_INSTALL_CMAKEDIR}/templates" RENAME clap_entry.cpp.in)
install(FILES "${KEEL_ROOT}/formats/vst3/entry.cpp.in" DESTINATION "${KEEL_INSTALL_CMAKEDIR}/templates" RENAME vst3_entry.cpp.in)
install(FILES "${KEEL_ROOT}/app/main.cpp.in" DESTINATION "${KEEL_INSTALL_CMAKEDIR}/templates" RENAME app_main.cpp.in)
install(FILES "${KEEL_GUARD_SOURCE}" "${KEEL_TEST_MAIN}" "${KEEL_BENCH_MAIN}" DESTINATION "${KEEL_SDK_DATADIR}/src")
install(FILES "${KEEL_ROOT}/tools/render/main.cpp" "${KEEL_ROOT}/tools/render/report.cpp" "${KEEL_ROOT}/tools/render/report.hpp"
  DESTINATION "${KEEL_SDK_DATADIR}/tools/render")
install(FILES "${KEEL_ROOT}/tools/vst3/module_info.cpp" DESTINATION "${KEEL_SDK_DATADIR}/tools/vst3")
install(FILES "${KEEL_ROOT}/tools/exports/check_exports.py" DESTINATION "${KEEL_SDK_DATADIR}/tools/exports")
# The Windows installer's sources: a product builds its own Setup program and keel-pack against the SDK.
install(DIRECTORY "${KEEL_ROOT}/tools/installer/src/" DESTINATION "${KEEL_SDK_DATADIR}/tools/installer")
install(FILES "${KEEL_ROOT}/scripts/validate_clap.py" "${KEEL_ROOT}/scripts/validate_vst3.py"
  DESTINATION "${KEEL_SDK_DATADIR}/scripts")

# The keel command line: `keel new --external` scaffolds a product from these templates, and
# keel_embed_resources() runs `keel embed`. Its own tests stay in the tree.
install(DIRECTORY "${KEEL_ROOT}/tools/keel/"
  DESTINATION "${KEEL_SDK_DATADIR}/tools/keel"
  PATTERN "tests" EXCLUDE
  PATTERN "__pycache__" EXCLUDE
  PATTERN "*.pyc" EXCLUDE)

# ---- what a distributed product owes, and the version -----------------------------------------
install(FILES "${KEEL_ROOT}/LICENSE" "${KEEL_ROOT}/NOTICES.md" "${KEEL_ROOT}/sbom.cdx.json" DESTINATION "${KEEL_SDK_DATADIR}")
install(FILES "${KEEL_ROOT}/docs/GETTING_STARTED.md" DESTINATION "${KEEL_SDK_DATADIR}/docs")
# Example consumers of public API, which a developer can copy and build against this SDK. The
# stream and pitched sampler examples use an experimental API and stay in the source tree.
install(FILES
  "${KEEL_ROOT}/examples/rate_convert/CMakeLists.txt"
  "${KEEL_ROOT}/examples/rate_convert/main.cpp"
  "${KEEL_ROOT}/examples/rate_convert/README.md"
  DESTINATION "${KEEL_SDK_DATADIR}/examples/rate_convert")
install(FILES
  "${KEEL_ROOT}/examples/curve_shaper/CMakeLists.txt"
  "${KEEL_ROOT}/examples/curve_shaper/main.cpp"
  "${KEEL_ROOT}/examples/curve_shaper/shaping_path.hpp"
  "${KEEL_ROOT}/examples/curve_shaper/fold.txt"
  "${KEEL_ROOT}/examples/curve_shaper/README.md"
  DESTINATION "${KEEL_SDK_DATADIR}/examples/curve_shaper")
# Every licence text NOTICES.md points at, at the same relative path, so that the notices are true
# in the installed SDK as well as in the tree.
file(GLOB _keel_manifests "${KEEL_ROOT}/third_party/*/MANIFEST.json")
foreach(_keel_manifest IN LISTS _keel_manifests)
  file(READ "${_keel_manifest}" _keel_manifest_json)
  string(JSON _keel_licence_file ERROR_VARIABLE _keel_json_error GET "${_keel_manifest_json}" license_file)
  if(_keel_json_error)
    message(FATAL_ERROR "Keel: ${_keel_manifest} has no license_file (docs/DEPENDENCIES.md)")
  endif()
  get_filename_component(_keel_dependency_dir "${_keel_manifest}" DIRECTORY)
  get_filename_component(_keel_dependency "${_keel_dependency_dir}" NAME)
  get_filename_component(_keel_licence_subdir "${_keel_licence_file}" DIRECTORY)
  install(FILES "${_keel_dependency_dir}/${_keel_licence_file}"
    DESTINATION "${KEEL_SDK_DATADIR}/third_party/${_keel_dependency}/${_keel_licence_subdir}")
endforeach()
# FreeType's LICENSE.TXT offers two licences and points at FTL.TXT for the one Keel takes.
install(FILES "${KEEL_ROOT}/third_party/freetype/FTL.TXT" DESTINATION "${KEEL_SDK_DATADIR}/third_party/freetype")
file(WRITE "${CMAKE_BINARY_DIR}/keel_sdk/VERSION" "${PROJECT_VERSION}\n")
install(FILES "${CMAKE_BINARY_DIR}/keel_sdk/VERSION" DESTINATION "${KEEL_SDK_DATADIR}")

# ---- the package ---------------------------------------------------------------------------------
# What a product has to match is recorded here and checked when it finds the package: the compiler,
# the SIMD baseline (part of the headers) and the runtime library (part of every object).
set(KEEL_SDK_MSVC_RUNTIME "${CMAKE_MSVC_RUNTIME_LIBRARY}")
configure_package_config_file("${KEEL_ROOT}/cmake/KeelConfig.cmake.in" "${CMAKE_BINARY_DIR}/keel_sdk/KeelConfig.cmake"
  INSTALL_DESTINATION "${KEEL_INSTALL_CMAKEDIR}"
  PATH_VARS KEEL_SDK_DATADIR)
# Within 0.x a minor version is where incompatible changes are allowed, so a product asking for 0.1
# accepts 0.1.z and nothing newer (docs/SDK.md).
write_basic_package_version_file("${CMAKE_BINARY_DIR}/keel_sdk/KeelConfigVersion.cmake"
  VERSION "${PROJECT_VERSION}"
  COMPATIBILITY SameMinorVersion)
install(FILES "${CMAKE_BINARY_DIR}/keel_sdk/KeelConfig.cmake" "${CMAKE_BINARY_DIR}/keel_sdk/KeelConfigVersion.cmake"
  DESTINATION "${KEEL_INSTALL_CMAKEDIR}")

# ---- the install audit, in every build leg ----------------------------------------------------------
# Installs this configuration to a scratch prefix and checks that nothing names the source or build
# tree and that every installed header's includes resolve inside the SDK. The full proof - products
# built against the SDK from outside the tree - is the SDK leg (scripts/sdk_smoke.py).
find_package(Python3 COMPONENTS Interpreter QUIET)
if(KEEL_BUILD_TESTS AND Python3_Interpreter_FOUND)
  add_test(NAME keel_sdk_audit_selftest COMMAND ${Python3_EXECUTABLE} "${KEEL_ROOT}/scripts/sdk_audit_test.py")
  add_test(NAME keel_check_install
    COMMAND ${Python3_EXECUTABLE} "${KEEL_ROOT}/scripts/sdk_audit.py" install-tree
            --cmake "${CMAKE_COMMAND}" --build-dir "${CMAKE_BINARY_DIR}" --config $<CONFIG>
            --forbid "${KEEL_ROOT}" --forbid "${CMAKE_BINARY_DIR}")
  set_tests_properties(keel_check_install PROPERTIES TIMEOUT 600)
endif()
