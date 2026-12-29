keel_add_module(audio DEPENDS base simd)

keel_add_simd_kernels(keel_audio
  SOURCES "${KEEL_ROOT}/keel/audio/src/kernels/audio_kernels.cpp"
  DEPENDS keel::base keel::simd)
