keel_add_module(simd DEPENDS base)

# Lane-level tests are compiled once per instruction-set target so that every implementation
# (baseline SSE4/NEON, AVX2) is exercised on hardware that supports it.
if(KEEL_BUILD_TESTS)
  keel_add_simd_kernels(keel_simd_tests
    SOURCES "${KEEL_ROOT}/keel/simd/tests/kernels/vec_lanes.cpp"
    DEPENDS keel::simd keel::testing)
endif()
