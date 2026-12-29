keel_add_module(processor DEPENDS base rt audio events dsp state params)

# The tick iterator suite is ported from Substrate's core module and stays in Catch2 (docs/TESTING.md).
keel_add_catch_tests(processor)
