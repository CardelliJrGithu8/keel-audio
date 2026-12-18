keel_add_module(params DEPENDS base rt dsp state)

# Test suites ported from Substrate use Catch2 (docs/TESTING.md).
keel_add_catch_tests(params)
