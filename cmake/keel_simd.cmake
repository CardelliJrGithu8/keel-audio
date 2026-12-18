# Multi-target compilation of SIMD kernels. See docs/adr/0004-simd-and-dispatch.md.
#
# Kernel sources are compiled once per instruction-set target. No architecture flags are used:
# on MSVC every intrinsic is available without /arch, and on Clang/GCC the simd headers put a
# per-function target attribute (KEEL_SIMD_ATTR) on every function that touches wide vectors.
# Scalar code in a kernel unit therefore keeps the baseline encoding, so identical inline
# functions in different target units stay identical (no one-definition-rule hazard).
# Each compilation defines KEEL_SIMD_TARGET_NAME=<target>, KEEL_SIMD_TARGET_<TARGET>=1 and
# KEEL_SIMD_MULTI_TARGET=1; kernel code lives in a namespace named by KEEL_SIMD_TARGET_NAME.

include_guard(GLOBAL)

set(KEEL_SIMD_TARGETS baseline)
if(KEEL_ARCH_X64 AND NOT KEEL_X86_BASELINE STREQUAL "v3")
  list(APPEND KEEL_SIMD_TARGETS avx2)
endif()

# keel_add_simd_kernels(<target> SOURCES <file>... [DEPENDS <target>...])
# Compiles the sources once per entry in KEEL_SIMD_TARGETS and adds the objects to <target>.
function(keel_add_simd_kernels TARGET)
  cmake_parse_arguments(KS "" "" "SOURCES;DEPENDS" ${ARGN})
  foreach(tgt ${KEEL_SIMD_TARGETS})
    set(obj "${TARGET}_simd_${tgt}")
    string(TOUPPER "${tgt}" TGT)
    add_library(${obj} OBJECT ${KS_SOURCES})
    target_compile_definitions(${obj} PRIVATE
      KEEL_SIMD_TARGET_NAME=${tgt} KEEL_SIMD_TARGET_${TGT}=1 KEEL_SIMD_MULTI_TARGET=1)
    target_link_libraries(${obj} PRIVATE ${KS_DEPENDS})
    target_include_directories(${obj} PRIVATE $<TARGET_PROPERTY:${TARGET},INCLUDE_DIRECTORIES>)
    keel_target_defaults(${obj})
    target_sources(${TARGET} PRIVATE $<TARGET_OBJECTS:${obj}>)
    set_property(GLOBAL APPEND PROPERTY KEEL_SIMD_OBJECT_TARGETS "${obj}")
  endforeach()
endfunction()
