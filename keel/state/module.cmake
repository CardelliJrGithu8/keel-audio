keel_add_module(state DEPENDS base)

# yyjson is an implementation detail of the JSON codec: PRIVATE, so it never leaks into a public
# header or onto a consumer (docs/DEPENDENCIES.md).
target_link_libraries(keel_state PRIVATE keel::yyjson)

# Test suites ported from Substrate use Catch2 (docs/TESTING.md).
keel_add_catch_tests(state)
