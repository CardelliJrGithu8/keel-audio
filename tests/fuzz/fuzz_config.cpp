// Fuzz target: the standalone application's configuration document and its command line. The
// input is a JSON document; split at NUL bytes it is also a command line.
#include <keel/app/app.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace keel;
    static const base::NonRealtime nrt;
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    app::Config config;
    static_cast<void>(config.applyJson(text));
    static_cast<void>(config.toJson());
    std::vector<std::string> words{"keel-app"};
    std::size_t start = 0;
    for (std::size_t i = 0; i <= size && words.size() < 32; ++i) {
        if (i == size || data[i] == 0) {
            if (i > start) {
                words.emplace_back(text.substr(start, i - start));
            }
            start = i + 1;
        }
    }
    std::vector<const char*> argv;
    for (const std::string& word : words) {
        argv.push_back(word.c_str());
    }
    static_cast<void>(app::parseCommandLine(nrt, static_cast<int>(argv.size()), argv.data()));
    return 0;
}
