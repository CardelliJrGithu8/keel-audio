# grains: the grain engine (Ring 3, docs/GRAINS.md), a port with adaptation of Substrate's
# granular module (ADR-0017): structure-of-arrays pool, the absolute-phase deterministic scheduler
# with derived randomness, the partitioned renderer with chunk-owned accumulation, the engine.
keel_add_module(grains DEPENDS base rt simd dsp audio)

# The batch renderer (eight grains per lane set) is compiled once per instruction-set target
# (docs/adr/0004); the scalar loop in src/renderer.cpp stays the reference.
keel_add_simd_kernels(keel_grains
  SOURCES "${KEEL_ROOT}/keel/grains/src/kernels/grain_kernels.cpp"
  DEPENDS keel::base keel::simd)
