# mod: the modulation engine (Ring 2, docs/MODULATION.md). Depends on params (it fills the
# pipeline's ModulationInput), never the other way round.
keel_add_module(mod DEPENDS base rt simd dsp events params state)

# The envelope lanes and the per-voice sums are compiled once per instruction-set target (M32,
# docs/adr/0004).
keel_add_simd_kernels(keel_mod
  SOURCES "${KEEL_ROOT}/keel/mod/src/kernels/mod_kernels.cpp"
  DEPENDS keel::base keel::simd keel::dsp keel::events keel::params)
