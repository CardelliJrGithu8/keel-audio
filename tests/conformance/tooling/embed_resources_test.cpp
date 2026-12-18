// keel_embed_resources with more files than a Windows command line holds (cmake/keel_resources.cmake).
// tests/CMakeLists.txt writes tiny files into the build tree, in a folder whose name has a space,
// until their quoted paths add up to twice cmd.exe's 8,191-character line. Before the helper passed
// its files in a list, a set that long built green with no table, or with the last one that fit:
// the product shipped yesterday's presets. Every file must be in the table under its own name and
// with its own bytes, and token.txt must hold this configure's token: in a tree that built the table
// before, a silent failure leaves a table that is otherwise right.

#include <keel/testing/test.hpp>

#include "embed_many.hpp"

#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>

namespace table = keel::resources::embed_many;

static_assert(KEEL_EMBED_MANY_CHARACTERS > 2 * 8191, "the set must be longer than a command line, or this tests nothing");

KEEL_TEST(embed_resources_keeps_every_file_of_a_set_longer_than_a_command_line) {
    std::printf("  %zu files embedded of %d and the token, %d characters of quoted paths\n", table::count(), KEEL_EMBED_MANY_COUNT,
                KEEL_EMBED_MANY_CHARACTERS);
    const table::Entry* token = table::find("token.txt");
    KEEL_REQUIRE(token != nullptr);
    const std::string_view embedded(reinterpret_cast<const char*>(token->data), token->size);
    std::printf("  token: this configure's %s, the table's %.*s\n", KEEL_EMBED_MANY_TOKEN, static_cast<int>(embedded.size()),
                embedded.data());
    KEEL_REQUIRE_EQ(embedded, std::string_view(KEEL_EMBED_MANY_TOKEN));
    KEEL_REQUIRE_EQ(table::count(), static_cast<std::size_t>(KEEL_EMBED_MANY_COUNT) + 1);
    for (int i = 1; i <= KEEL_EMBED_MANY_COUNT; ++i) {
        const std::string name = "resource " + std::to_string(i) + ".txt";
        const table::Entry* entry = table::find(name);
        KEEL_REQUIRE(entry != nullptr);
        KEEL_REQUIRE_EQ(entry->name, std::string_view(name));
        const std::string expected = std::to_string(i);
        KEEL_REQUIRE_EQ(std::string_view(reinterpret_cast<const char*>(entry->data), entry->size), std::string_view(expected));
    }
}
