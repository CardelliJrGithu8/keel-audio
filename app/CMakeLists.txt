# The application shell (Ring 5, docs/ARCHITECTURE.md §12) and keel_add_standalone_app().

include("${CMAKE_CURRENT_SOURCE_DIR}/module.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/keel_app.cmake")

# The examples as standalone applications (KEEL_BUILD_EXAMPLES).
if(KEEL_BUILD_EXAMPLES)
  # The reference chain as a standalone application: the M7 end-to-end artifact.
  if(KEEL_BUILD_UI)
    keel_add_standalone_app(keel_reference_chain_app
      MODEL keel::examples::ReferenceChain
      HEADER keel/examples/reference_chain.hpp
      EDITOR keel::examples::ReferenceChainEditor
      EDITOR_HEADER keel/examples/reference_chain_editor.hpp
      OUTPUT_NAME "keel-reference-chain"
      DEPENDS keel::example_reference_chain keel::example_reference_chain_editor)
  else()
    keel_add_standalone_app(keel_reference_chain_app
      MODEL keel::examples::ReferenceChain
      HEADER keel/examples/reference_chain.hpp
      OUTPUT_NAME "keel-reference-chain"
      DEPENDS keel::example_reference_chain)
  endif()

  # The poly synth as a standalone application, with its editor when the UI is built (M16).
  set(KEEL_POLY_SYNTH_EDITOR_ARGS "")
  set(KEEL_POLY_SYNTH_EDITOR_LIBS "")
  if(KEEL_BUILD_UI)
    set(KEEL_POLY_SYNTH_EDITOR_ARGS EDITOR keel::examples::PolySynthEditor EDITOR_HEADER keel/examples/poly_synth_editor.hpp)
    set(KEEL_POLY_SYNTH_EDITOR_LIBS keel::example_poly_synth_editor)
  endif()
  keel_add_standalone_app(keel_poly_synth_app
    MODEL keel::examples::PolySynth
    HEADER keel/examples/poly_synth.hpp
    ${KEEL_POLY_SYNTH_EDITOR_ARGS}
    OUTPUT_NAME "keel-poly-synth"
    DEPENDS keel::example_poly_synth ${KEEL_POLY_SYNTH_EDITOR_LIBS})

  # The spectral freeze as a standalone application (headless; it processes the input device).
  keel_add_standalone_app(keel_spectral_freeze_app
    MODEL keel::examples::SpectralFreeze
    HEADER keel/examples/spectral_freeze.hpp
    OUTPUT_NAME "keel-spectral-freeze"
    DEPENDS keel::example_spectral_freeze)

  # The granular sketch as a standalone application (headless; it granulates the input device).
  keel_add_standalone_app(keel_granular_sketch_app
    MODEL keel::examples::GranularSketch
    HEADER keel/examples/granular_sketch.hpp
    OUTPUT_NAME "keel-granular-sketch"
    DEPENDS keel::example_granular_sketch)
endif()
