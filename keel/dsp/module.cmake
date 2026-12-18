keel_add_module(dsp DEPENDS base rt simd)

# Contraction deliberately ON for this one test file under clang, after the targets' own
# -ffp-contract=off: AllpassRuns<N>::tick, inlined into an including file built that way, must keep its
# bits through its own KEEL_NO_CONTRACT (tests/allpass_contract_test.cpp, docs/DSP_DESIGN.md §10).
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  if(MSVC)
    set_source_files_properties("${KEEL_ROOT}/keel/dsp/tests/allpass_contract_test.cpp" PROPERTIES COMPILE_OPTIONS "/clang:-ffp-contract=on")
  else()
    set_source_files_properties("${KEEL_ROOT}/keel/dsp/tests/allpass_contract_test.cpp" PROPERTIES COMPILE_OPTIONS "-ffp-contract=on")
  endif()
endif()

# The FFT butterflies and the allpass lanes are compiled once per instruction-set target (docs/adr/0004).
keel_add_simd_kernels(keel_dsp
  SOURCES "${KEEL_ROOT}/keel/dsp/src/kernels/fft_kernels.cpp" "${KEEL_ROOT}/keel/dsp/src/kernels/allpass_kernels.cpp"
  DEPENDS keel::base keel::simd)

# Test suites ported from Substrate use Catch2 (docs/TESTING.md).
keel_add_catch_tests(dsp)
