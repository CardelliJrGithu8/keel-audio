#include <keel/base/static_string.hpp>
#include <keel/testing/test.hpp>

#include <limits>
#include <string_view>

using namespace keel::base;

KEEL_TEST(static_string_append_and_truncate) {
    StaticString<8> text;
    KEEL_CHECK(text.empty());
    KEEL_CHECK(text.append("hello"));
    KEEL_CHECK_EQ(text.size(), std::size_t{5});
    KEEL_CHECK(!text.append(" world")); // truncated
    KEEL_CHECK_EQ(text.view(), std::string_view{"hello wo"});
    KEEL_CHECK(text.full());
    KEEL_CHECK_EQ(text.c_str()[8], '\0');
    text.clear();
    KEEL_CHECK(text.empty());
    KEEL_CHECK(text.set("abc"));
    KEEL_CHECK(text == std::string_view{"abc"});
}

KEEL_TEST(static_string_formats_integers) {
    StaticString<64> text;
    KEEL_CHECK(text.appendInt(0));
    KEEL_CHECK(text.append(' '));
    KEEL_CHECK(text.appendInt(-42));
    KEEL_CHECK(text.append(' '));
    KEEL_CHECK(text.appendUint(std::numeric_limits<uint64_t>::max()));
    KEEL_CHECK(text.append(' '));
    KEEL_CHECK(text.appendInt(std::numeric_limits<int64_t>::min()));
    KEEL_CHECK_EQ(text.view(), std::string_view{"0 -42 18446744073709551615 -9223372036854775808"});
}

KEEL_TEST(static_string_formats_fixed_point) {
    StaticString<64> text;
    KEEL_CHECK(text.appendFixed(3.14159, 3));
    KEEL_CHECK(text.append(' '));
    KEEL_CHECK(text.appendFixed(-0.5, 1));
    KEEL_CHECK(text.append(' '));
    KEEL_CHECK(text.appendFixed(2.0, 0));
    KEEL_CHECK(text.append(' '));
    KEEL_CHECK(text.appendFixed(0.0049, 2));
    KEEL_CHECK(text.append(' '));
    KEEL_CHECK(text.appendFixed(std::numeric_limits<double>::infinity(), 2));
    KEEL_CHECK_EQ(text.view(), std::string_view{"3.142 -0.5 2 0.00 inf"});
}

KEEL_TEST(static_string_fixed_point_keeps_its_digits_where_the_scaled_value_passes_64_bits) {
    // 2e10 with nine decimals and 5e15 with four are 2e19 and 5e19 once scaled: past 2^64, where the
    // conversion to an integer was undefined and the digits were garbage. Rounding still carries.
    StaticString<96> text;
    KEEL_CHECK(text.appendFixed(2.0e10, 9));
    KEEL_CHECK(text.append(' '));
    KEEL_CHECK(text.appendFixed(5.0e15, 4));
    KEEL_CHECK(text.append(' '));
    KEEL_CHECK(text.appendFixed(-123456789012.5, 6));
    KEEL_CHECK(text.append(' '));
    KEEL_CHECK(text.appendFixed(0.9999996, 6));
    KEEL_CHECK(text.append(' '));
    KEEL_CHECK(text.appendFixed(1.5, 0));
    KEEL_CHECK(text.append(' '));
    KEEL_CHECK(text.appendFixed(-0.0004, 3));
    KEEL_CHECK_EQ(text.view(),
                  std::string_view{"20000000000.000000000 5000000000000000.0000 -123456789012.500000 1.000000 2 0.000"});
}

KEEL_TEST(static_string_constexpr_construction) {
    constexpr StaticString<16> text{"const"};
    static_assert(text.size() == 5);
    static_assert(text.view() == std::string_view{"const"});
    KEEL_CHECK_EQ(text.view(), std::string_view{"const"});
}
