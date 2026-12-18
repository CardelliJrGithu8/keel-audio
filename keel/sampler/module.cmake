# sampler: native/fixed-pitch regions and loop overlaps (Ring 3, ADR-0032/0034/0035).
keel_add_module(sampler DEPENDS base audio audiofile dsp events voices)
if(TARGET keel_sampler_tests)
  target_link_libraries(keel_sampler_tests PRIVATE keel::processor)
endif()
