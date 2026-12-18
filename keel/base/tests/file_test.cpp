// base::File and the path helpers with names outside ASCII (keel/base/path.hpp). A write and a read
// through the same narrow API agree on a wrong name, so every file here is created or checked through
// the file system's own names (std::filesystem from char8_t text), not through the code under test
// alone. 音 is outside every Western code page; é is inside 1252 but not ASCII.

#include <keel/base/file.hpp>
#include <keel/base/path.hpp>
#include <keel/base/platform.hpp>
#include <keel/testing/test.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#if KEEL_OS_WINDOWS
#include <windows.h>
#endif

using namespace keel;

namespace {

namespace fs = std::filesystem;

struct TempDir {
    fs::path path;
    TempDir() {
        std::error_code ec;
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path(ec) / ("keel-base-file-test-" + std::to_string(stamp));
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::string utf8(const fs::path& path) {
    const std::u8string text = path.u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

} // namespace

KEEL_TEST(base_file_opens_writes_and_removes_utf8_paths_outside_ascii) {
    base::NonRealtime nrt;
    TempDir dir;
    for (const std::u8string& name : {std::u8string(u8"\u97f3.bin"), std::u8string(u8"\u00e9t\u00e9.bin")}) {
        const fs::path made = dir.path / fs::path(name);
        {
            std::ofstream out(made, std::ios::binary);
            out << "abc";
        }
        const std::string madePath = utf8(made);
        const base::Result<std::vector<std::byte>> read = base::readFile(nrt, madePath.c_str());
        KEEL_REQUIRE(read.ok());
        KEEL_CHECK_EQ(read.value().size(), std::size_t{3});
        KEEL_CHECK(base::fileExists(nrt, madePath.c_str()));

        const fs::path written = dir.path / fs::path(u8"w-" + name);
        const std::string writtenPath = utf8(written);
        const std::byte data[2] = {std::byte{1}, std::byte{2}};
        KEEL_REQUIRE(base::writeFile(nrt, writtenPath.c_str(), data).ok());
        std::error_code ec;
        KEEL_CHECK(fs::exists(written, ec)); // under its own name, not a code-page misreading of it
        KEEL_CHECK_EQ(fs::file_size(written, ec), std::uintmax_t{2});
        KEEL_CHECK(base::removeFile(nrt, writtenPath.c_str()).ok());
        KEEL_CHECK_FALSE(fs::exists(written, ec));
        std::printf("    %s: read %zu bytes, wrote, found and removed through base::File\n", madePath.c_str() + utf8(dir.path).size() + 1,
                    read.value().size());
    }
}

KEEL_TEST(base_file_an_atomic_write_leaves_the_old_file_or_the_new_one_and_never_a_part_of_either) {
    // What a person made is replaced through a new file that takes the old one's name in one step
    // (file.hpp). writeFile empties the file first, and every save, rename and retag of a user preset
    // went through it until 2026-11-11: a crash or a full disk in between left the only copy empty.
    base::NonRealtime nrt;
    TempDir dir;
    const fs::path target = dir.path / fs::path(u8"\u97f3 preset.json");
    const std::string path = utf8(target);
    auto bytesOf = [](std::string_view text) { return std::as_bytes(std::span<const char>(text.data(), text.size())); };
    auto contents = [&]() -> std::string {
        const base::Result<std::vector<std::byte>> read = base::readFile(nrt, path.c_str());
        if (!read.ok()) {
            return "<unreadable>";
        }
        return std::string(reinterpret_cast<const char*>(read.value().data()), read.value().size());
    };
    auto entries = [&] {
        std::size_t count = 0;
        std::error_code ec;
        for (fs::directory_iterator it(dir.path, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            ++count;
        }
        return count;
    };

    // A new file, a longer one over it, a shorter one over that, an empty one: each whole, each under
    // the name itself (a name outside every Western code page), and nothing else left in the folder.
    KEEL_REQUIRE(base::writeFileAtomic(nrt, path.c_str(), bytesOf("first")).ok());
    KEEL_CHECK(contents() == "first");
    std::error_code ec;
    KEEL_CHECK(fs::exists(target, ec));
    KEEL_CHECK_EQ(entries(), std::size_t{1});
    KEEL_REQUIRE(base::writeFileAtomic(nrt, path.c_str(), bytesOf("the second, longer")).ok());
    KEEL_CHECK(contents() == "the second, longer");
    KEEL_REQUIRE(base::writeFileAtomic(nrt, path.c_str(), bytesOf("3")).ok());
    KEEL_CHECK(contents() == "3");
    KEEL_REQUIRE(base::writeFileAtomic(nrt, path.c_str(), {}).ok());
    KEEL_CHECK(contents().empty());
    KEEL_REQUIRE(base::writeFileAtomic(nrt, path.c_str(), bytesOf("kept")).ok());
    KEEL_CHECK_EQ(entries(), std::size_t{1});

#if KEEL_OS_WINDOWS
    // A write that cannot finish. The file is held open the way a host or a scanner holds one it is
    // reading, and Windows will not put another file in its place: the write says so, the file is what
    // it was, and the unfinished copy is gone. (A write in place would have gone through, and through
    // the old contents.)
    {
        base::File held;
        KEEL_REQUIRE(held.open(nrt, path.c_str(), base::File::Mode::Read).ok());
        const base::Status refused = base::writeFileAtomic(nrt, path.c_str(), bytesOf("lost"));
        KEEL_CHECK(!refused.ok());
    }
    KEEL_CHECK(contents() == "kept");
    KEEL_CHECK_EQ(entries(), std::size_t{1});
#endif

    // Nowhere to write: an error, and nothing made.
    const std::string nowhere = utf8(dir.path / "missing" / "x.json");
    KEEL_CHECK(!base::writeFileAtomic(nrt, nowhere.c_str(), bytesOf("x")).ok());
    KEEL_CHECK(!base::writeFileAtomic(nrt, nullptr, bytesOf("x")).ok());
    KEEL_CHECK_EQ(entries(), std::size_t{1});

    // sync() is flush() and the device: it needs an open file.
    base::File file;
    KEEL_CHECK(!file.sync().ok());
    const std::string synced = utf8(dir.path / "synced.bin");
    KEEL_REQUIRE(file.open(nrt, synced.c_str(), base::File::Mode::Write).ok());
    KEEL_REQUIRE(file.write(bytesOf("abc")).ok());
    KEEL_CHECK(file.sync().ok());
    file.close();
    KEEL_CHECK_EQ(fs::file_size(dir.path / "synced.bin", ec), std::uintmax_t{3});
}

KEEL_TEST(base_path_round_trips_utf8_and_never_fails) {
    const std::string text = "\xE9\x9F\xB3 \xC3\xA9t\xC3\xA9"; // "音 été"
    const fs::path path = base::pathFromUtf8(text);
    KEEL_CHECK(path == fs::path(u8"\u97f3 \u00e9t\u00e9"));
    KEEL_CHECK(base::utf8FromPath(path) == text);
    KEEL_CHECK(base::pathFromUtf8("").empty());
    KEEL_CHECK(base::utf8FromPath(fs::path()).empty());
#if KEEL_OS_WINDOWS
    // An unpaired surrogate is a legal Windows name that is not UTF-16; path::string() would end the
    // process on it, and the helper gives U+FFFD in its place.
    const std::wstring lone{L'a', static_cast<wchar_t>(0xD800), L'b'};
    KEEL_CHECK(base::utf8FromPath(fs::path(lone)) == "a\xEF\xBF\xBD" "b");
#endif
}

#if KEEL_OS_WINDOWS
// Text that is not UTF-8 came from a narrow API in the code page (a command line, getenv), and is read
// in the code page as the C runtime always read it, so such a caller keeps working. Checked on a 1252
// machine, where the byte 0xE9 alone is é and is not valid UTF-8.
KEEL_TEST(base_file_reads_text_that_is_not_utf8_in_the_code_page) {
    if (GetACP() != 1252) {
        std::printf("    skipped: the ANSI code page is %u, and the case is written for 1252\n", GetACP());
        return;
    }
    base::NonRealtime nrt;
    TempDir dir;
    const fs::path made = dir.path / fs::path(u8"caf\u00e9.bin");
    {
        std::ofstream out(made, std::ios::binary);
        out << "xyz";
    }
    const std::string ansi = dir.path.string() + "\\caf\xE9.bin";
    KEEL_CHECK(base::pathFromUtf8(ansi) == made);
    const base::Result<std::vector<std::byte>> read = base::readFile(nrt, ansi.c_str());
    KEEL_REQUIRE(read.ok());
    KEEL_CHECK_EQ(read.value().size(), std::size_t{3});
}
#endif
