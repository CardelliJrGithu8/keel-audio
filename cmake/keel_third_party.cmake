# Vendored third-party dependencies (docs/DEPENDENCIES.md, docs/adr/0012).

include_guard(GLOBAL)

# Catch2 v3 for test executables only. It is built with its own flags (exceptions on), never with
# Keel's warning set, and never linked into a shipped artifact.
if(KEEL_BUILD_TESTS)
  set(CATCH_INSTALL_DOCS OFF CACHE BOOL "" FORCE)
  set(CATCH_INSTALL_EXTRAS OFF CACHE BOOL "" FORCE)
  set(CATCH_DEVELOPMENT_BUILD OFF CACHE BOOL "" FORCE)
  set(BUILD_TESTING OFF)
  add_subdirectory("${KEEL_ROOT}/third_party/catch2" EXCLUDE_FROM_ALL)
  if(KEEL_COMPILER_FRONTEND_MSVC)
    # Catch2 is compiled with exceptions; CMake's default /EHsc was removed globally, so restore it here.
    target_compile_options(Catch2 PRIVATE /EHsc)
    target_compile_options(Catch2WithMain PRIVATE /EHsc)
  endif()
endif()

# yyjson (MIT): JSON reader/writer behind keel::state's codec. Linked PRIVATE by keel_state so the
# header never reaches a public interface (docs/DEPENDENCIES.md). Compiled as C with its defaults.
add_library(keel_yyjson STATIC "${KEEL_ROOT}/third_party/yyjson/yyjson.c")
add_library(keel::yyjson ALIAS keel_yyjson)
target_include_directories(keel_yyjson SYSTEM PUBLIC "$<BUILD_INTERFACE:${KEEL_ROOT}/third_party/yyjson>")
set_target_properties(keel_yyjson PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
# yyjson gives its API default visibility on GCC and Clang, past the preset; an empty yyjson_api lets the
# preset hide it, as Windows already does (its branch is empty unless YYJSON_EXPORTS is set).
target_compile_definitions(keel_yyjson PUBLIC "yyjson_api=")

# VST3 interfaces (MIT since SDK 3.8): the interface headers behind formats/vst3 plus the four
# base translation units they need (FUID, the core interface ids, string helpers). The SDK's
# helper library is not built (ADR-0010).
add_library(keel_vst3_interfaces STATIC
  "${KEEL_ROOT}/third_party/vst3/pluginterfaces/base/funknown.cpp"
  "${KEEL_ROOT}/third_party/vst3/pluginterfaces/base/coreiids.cpp"
  "${KEEL_ROOT}/third_party/vst3/pluginterfaces/base/conststringtable.cpp"
  "${KEEL_ROOT}/third_party/vst3/pluginterfaces/base/ustring.cpp")
add_library(keel::vst3_interfaces ALIAS keel_vst3_interfaces)
target_include_directories(keel_vst3_interfaces SYSTEM PUBLIC
  "$<BUILD_INTERFACE:${KEEL_ROOT}/third_party/vst3>" "$<INSTALL_INTERFACE:include/keel-third-party/vst3>")
target_compile_features(keel_vst3_interfaces PUBLIC cxx_std_17)
if(MSVC)
  target_compile_options(keel_vst3_interfaces PRIVATE /w)
  target_compile_definitions(keel_vst3_interfaces PRIVATE _CRT_SECURE_NO_WARNINGS)
  if(NOT KEEL_COMPILER_IS_CLANG)
    target_compile_options(keel_vst3_interfaces PRIVATE /EHs-c- /GR-)
    target_compile_definitions(keel_vst3_interfaces PRIVATE _HAS_EXCEPTIONS=0)
  endif()
else()
  target_compile_options(keel_vst3_interfaces PRIVATE -w)
endif()
if(WIN32)
  target_link_libraries(keel_vst3_interfaces PUBLIC ole32)
endif()
target_compile_definitions(keel_vst3_interfaces PRIVATE $<$<CONFIG:Debug>:DEVELOPMENT=1> $<$<NOT:$<CONFIG:Debug>>:RELEASE=1>)

# CLAP headers (MIT): the plugin ABI behind formats/clap. An interface target so the include path
# reaches only the adapter and the bundle entry translation units (docs/DEPENDENCIES.md).
add_library(keel_clap_headers INTERFACE)
add_library(keel::clap_headers ALIAS keel_clap_headers)
target_include_directories(keel_clap_headers SYSTEM INTERFACE
  "$<BUILD_INTERFACE:${KEEL_ROOT}/third_party/clap/include>" "$<INSTALL_INTERFACE:include/keel-third-party/clap>")

# stb_image and stb_image_write (MIT / public domain): PNG, JPEG and friends behind keel::image.
# The implementation translation unit lives here so that the headers compile with the library's
# own expectations rather than Keel's warning set; keel_image links it PRIVATE.
add_library(keel_stb STATIC "${KEEL_ROOT}/third_party/stb/keel_stb_impl.c")
add_library(keel::stb ALIAS keel_stb)
target_include_directories(keel_stb SYSTEM PUBLIC "$<BUILD_INTERFACE:${KEEL_ROOT}/third_party/stb>")
set_target_properties(keel_stb PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
if(KEEL_COMPILER_FRONTEND_MSVC)
  target_compile_definitions(keel_stb PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# dr_flac (public domain / MIT-0): FLAC decoding behind keel::audiofile. Same shape as stb: a Keel
# implementation translation unit picks the feature macros, the headers compile with the library's
# own expectations rather than Keel's warning set, and keel_audiofile links it PRIVATE.
add_library(keel_dr_flac STATIC "${KEEL_ROOT}/third_party/dr_libs/keel_dr_flac_impl.c")
add_library(keel::dr_flac ALIAS keel_dr_flac)
target_include_directories(keel_dr_flac SYSTEM PUBLIC "$<BUILD_INTERFACE:${KEEL_ROOT}/third_party/dr_libs>")
set_target_properties(keel_dr_flac PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
if(KEEL_COMPILER_FRONTEND_MSVC)
  target_compile_definitions(keel_dr_flac PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# FreeType (FTL): glyph rasterisation behind keel::ui::text. Built from the module sources with
# Keel's option and module headers (third_party/freetype/keel); no zlib, png, harfbuzz or brotli.
if(KEEL_BUILD_UI)
  set(_ft "${KEEL_ROOT}/third_party/freetype")
  add_library(keel_freetype STATIC
    "${_ft}/src/base/ftbase.c" "${_ft}/src/base/ftinit.c" "${_ft}/src/base/ftsystem.c" "${_ft}/src/base/ftdebug.c"
    "${_ft}/src/base/ftglyph.c" "${_ft}/src/base/ftbitmap.c" "${_ft}/src/base/ftbbox.c" "${_ft}/src/base/ftmm.c"
    "${_ft}/src/autofit/autofit.c" "${_ft}/src/truetype/truetype.c" "${_ft}/src/cff/cff.c"
    "${_ft}/src/psaux/psaux.c" "${_ft}/src/pshinter/pshinter.c" "${_ft}/src/psnames/psnames.c"
    "${_ft}/src/sfnt/sfnt.c" "${_ft}/src/smooth/smooth.c")
  add_library(keel::freetype ALIAS keel_freetype)
  target_include_directories(keel_freetype SYSTEM PUBLIC "$<BUILD_INTERFACE:${_ft}/include>" "$<BUILD_INTERFACE:${_ft}/keel>")
  target_compile_definitions(keel_freetype
    PRIVATE FT2_BUILD_LIBRARY
    PUBLIC "FT_CONFIG_OPTIONS_H=<keel_ftoption.h>" "FT_CONFIG_MODULES_H=<keel_ftmodule.h>")
  set_target_properties(keel_freetype PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
  if(KEEL_COMPILER_FRONTEND_MSVC)
    target_compile_definitions(keel_freetype PRIVATE _CRT_SECURE_NO_WARNINGS)
  endif()

  # HarfBuzz (MIT-style): text shaping behind keel::ui::text. The amalgamated source with no
  # platform integrations (no FreeType, ICU, GLib, CoreText or DirectWrite bindings).
  set(_hb "${KEEL_ROOT}/third_party/harfbuzz")
  add_library(keel_harfbuzz STATIC "${_hb}/src/harfbuzz.cc")
  add_library(keel::harfbuzz ALIAS keel_harfbuzz)
  target_include_directories(keel_harfbuzz SYSTEM PUBLIC "$<BUILD_INTERFACE:${_hb}/src>")
  target_compile_features(keel_harfbuzz PRIVATE cxx_std_17)
  set_target_properties(keel_harfbuzz PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden)
  if(KEEL_COMPILER_FRONTEND_MSVC)
    target_compile_definitions(keel_harfbuzz PRIVATE _CRT_SECURE_NO_WARNINGS _HAS_EXCEPTIONS=0)
    target_compile_options(keel_harfbuzz PRIVATE /utf-8 /EHs-c- /GR- /wd4267 /wd4244)
  else()
    target_compile_options(keel_harfbuzz PRIVATE -fno-exceptions -fno-rtti)
  endif()

  # Inter (OFL): the default UI face, embedded into a translation unit at build time.
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  set(_inter_cpp "${CMAKE_BINARY_DIR}/generated/keel/ui/text/inter_font.cpp")
  add_custom_command(
    OUTPUT "${_inter_cpp}"
    COMMAND ${Python3_EXECUTABLE} "${KEEL_ROOT}/scripts/embed_binary.py" "${KEEL_ROOT}/third_party/inter/InterVariable.ttf" "${_inter_cpp}" keelInterVariableFont
    DEPENDS "${KEEL_ROOT}/third_party/inter/InterVariable.ttf" "${KEEL_ROOT}/scripts/embed_binary.py"
    COMMENT "Embedding InterVariable.ttf"
    VERBATIM)
  add_library(keel_inter_font STATIC "${_inter_cpp}")
  add_library(keel::inter_font ALIAS keel_inter_font)
  set_target_properties(keel_inter_font PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

# The vendored libraries reach an installed SDK because a static library's private dependencies still
# have to reach the final link: keel_state links yyjson PRIVATE, but a product linking keel_state
# links yyjson too. They are exported for that and nothing else - none of their headers is installed,
# since every one sits behind a Keel interface (docs/DEPENDENCIES.md) - except the two plug-in ABIs,
# which a bundle's entry point compiles against in the product's own build (docs/SDK.md).
foreach(_keel_vendored keel_yyjson keel_vst3_interfaces keel_clap_headers keel_stb keel_dr_flac)
  string(REGEX REPLACE "^keel_" "" _keel_export_name "${_keel_vendored}")
  set_target_properties(${_keel_vendored} PROPERTIES EXPORT_NAME "${_keel_export_name}")
  set_property(GLOBAL APPEND PROPERTY KEEL_SDK_TARGETS ${_keel_vendored})
endforeach()
if(KEEL_BUILD_UI)
  foreach(_keel_vendored keel_freetype keel_harfbuzz keel_inter_font)
    string(REGEX REPLACE "^keel_" "" _keel_export_name "${_keel_vendored}")
    set_target_properties(${_keel_vendored} PROPERTIES EXPORT_NAME "${_keel_export_name}")
    set_property(GLOBAL APPEND PROPERTY KEEL_SDK_TARGETS ${_keel_vendored})
  endforeach()
endif()
