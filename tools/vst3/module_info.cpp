// Writes the moduleinfo.json of a Keel VST3 bundle from its actual factory (ADR-0026).
// Native Windows build tool only. Loads the module and queries metadata, never creates an
// audio processor or editor. The factory is released before ExitDll and FreeLibrary.

#include <keel/base/result.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/state/tree.hpp>

#include <pluginterfaces/base/funknown.h>
#include <pluginterfaces/base/ipluginbase.h>

#include <algorithm>
#include <bit>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>

#include <windows.h>

namespace {

namespace St = Steinberg;
using keel::base::BaseError;
using keel::base::baseError;
using keel::base::Result;
using keel::state::Tree;

struct Release {
    void operator()(St::FUnknown* object) const noexcept { object->release(); }
};

struct Module {
    using Initialize = bool (*)();
    using Finalize = bool (*)();
    HMODULE handle = nullptr;
    Finalize finalize = nullptr;
    bool initialized = false;

    ~Module() {
        if (initialized) {
            finalize();
        }
        if (handle != nullptr) {
            FreeLibrary(handle);
        }
    }
};

Result<std::string> utf8(std::wstring_view text) {
    if (text.empty()) {
        return std::string{};
    }
    const int length = static_cast<int>(text.size()); // Windows paths and factory fields are bounded
    const int bytes =
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, nullptr, 0, nullptr, nullptr);
    if (bytes == 0) {
        return baseError(BaseError::Corrupt, "factory metadata contains invalid UTF-16");
    }
    std::string result(static_cast<std::size_t>(bytes), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, result.data(), bytes, nullptr,
                            nullptr) != bytes) {
        return baseError(BaseError::Corrupt, "cannot convert factory metadata to UTF-8");
    }
    return result;
}

template <std::size_t N>
bool setText(Tree& tree, std::string_view key, const St::char8 (&text)[N]) {
    const auto end = std::find(std::begin(text), std::end(text), '\0');
    if (end == std::end(text)) {
        return false;
    }
    const int length = static_cast<int>(end - text);
    if (length != 0 && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, length, nullptr, 0) == 0) {
        return false; // reject invalid/truncated UTF-8 instead of writing the state codec's byte-string tag
    }
    tree.set(key, std::string(text, end));
    return true;
}

template <std::size_t N>
bool setText(Tree& tree, std::string_view key, const St::char16 (&text)[N]) {
    std::wstring wide;
    for (const auto code : text) {
        if (code == 0) {
            auto converted = utf8(wide);
            if (!converted) {
                return false;
            }
            tree.set(key, converted.value());
            return true;
        }
        wide.push_back(static_cast<wchar_t>(code));
    }
    return false;
}

Result<std::string> describe(HMODULE module, std::string_view moduleName) {
    using GetFactory = St::IPluginFactory*(PLUGIN_API*)();
    const auto getFactory = std::bit_cast<GetFactory>(GetProcAddress(module, "GetPluginFactory"));
    if (getFactory == nullptr) {
        return baseError(BaseError::Corrupt, "module has no GetPluginFactory export");
    }
    std::unique_ptr<St::IPluginFactory, Release> factory(getFactory());
    if (!factory || factory->countClasses() != 1) {
        return baseError(BaseError::Unsupported, "expected a Keel factory with one product class");
    }
    St::IPluginFactory3* unicode = nullptr;
    if (factory->queryInterface(St::IPluginFactory3::iid, reinterpret_cast<void**>(&unicode)) !=
            St::kResultOk ||
        unicode == nullptr) {
        return baseError(BaseError::Unsupported, "factory does not expose Unicode class information");
    }
    std::unique_ptr<St::IPluginFactory3, Release> factory3(unicode);
    St::PFactoryInfo info{};
    St::PClassInfoW classInfo{};
    if (factory->getFactoryInfo(&info) != St::kResultOk ||
        factory3->getClassInfoUnicode(0, &classInfo) != St::kResultOk) {
        return baseError(BaseError::Corrupt, "factory metadata query failed");
    }

    Tree root;
    root.set("Name", moduleName);
    if (!setText(root, "Version", classInfo.version)) {
        return baseError(BaseError::Corrupt, "invalid product version");
    }
    Tree& factoryInfo = root.child("Factory Info");
    if (!setText(factoryInfo, "Vendor", info.vendor) || !setText(factoryInfo, "URL", info.url) ||
        !setText(factoryInfo, "E-Mail", info.email)) {
        return baseError(BaseError::Corrupt,
                         "invalid UTF-8 in factory vendor, URL or email (check ABI string lengths)");
    }
    Tree& flags = factoryInfo.child("Flags");
    flags.set("Unicode", (info.flags & St::PFactoryInfo::kUnicode) != 0);
    flags.set("Classes Discardable", (info.flags & St::PFactoryInfo::kClassesDiscardable) != 0);
    flags.set("Component Non Discardable", (info.flags & St::PFactoryInfo::kComponentNonDiscardable) != 0);

    Tree product;
    char cid[33]{};
    St::FUID::fromTUID(classInfo.cid).toString(cid); // canonical UID text, including Windows COM byte order
    product.set("CID", cid);
    if (!setText(product, "Category", classInfo.category) || !setText(product, "Name", classInfo.name) ||
        !setText(product, "Vendor", classInfo.vendor) || !setText(product, "Version", classInfo.version) ||
        !setText(product, "SDKVersion", classInfo.sdkVersion)) {
        return baseError(BaseError::Corrupt, "invalid class metadata text");
    }
    Tree categories;
    if (!setText(categories, "text", classInfo.subCategories)) {
        return baseError(BaseError::Corrupt, "invalid subcategory text");
    }
    const std::string sub = categories.get<std::string>("text", "");
    auto& parts = product.array("Sub Categories");
    std::size_t start = 0;
    while (start < sub.size()) {
        const std::size_t end = sub.find('|', start);
        const auto part = sub.substr(start, end == std::string::npos ? end : end - start);
        if (!part.empty()) {
            parts.emplace_back(part);
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    product.set("Class Flags", classInfo.classFlags);
    product.set("Cardinality", classInfo.cardinality);
    product.set("Snapshots", keel::state::Array{}); // no snapshots or replacement-class promises yet
    root.array("Classes").emplace_back(std::move(product));
    std::string json = keel::state::json::encode(root, true);
    if (json.empty()) {
        return baseError(BaseError::OutOfMemory, "cannot encode module metadata");
    }
    json += '\n';
    return json;
}

bool matches(const std::filesystem::path& path, const std::string& expected) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return false;
    }
    // Bound the read to the generated metadata length; a stray large file must not allocate freely.
    std::string existing(expected.size(), '\0');
    input.read(existing.data(), static_cast<std::streamsize>(existing.size()));
    return input.gcount() == static_cast<std::streamsize>(existing.size()) && existing == expected &&
           input.peek() == std::char_traits<char>::eof() && !input.bad();
}

int fail(const char* message, DWORD code = ERROR_SUCCESS) {
    std::fprintf(stderr, "keel-vst3-info: %s", message);
    if (code != ERROR_SUCCESS) {
        std::fprintf(stderr, " (Windows error %lu)", code);
    }
    std::fputc('\n', stderr);
    return 1;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    const bool check = argc > 1 && std::wstring_view(argv[1]) == L"--check";
    if ((check && argc != 4) || (!check && argc != 3)) {
        std::fputs("usage: keel-vst3-info [--check] <plugin-binary.vst3> <moduleinfo.json>\n", stderr);
        return 2;
    }
    const int first = check ? 2 : 1;
    std::error_code error;
    const auto binary = std::filesystem::absolute(argv[first], error);
    if (error) {
        return fail("cannot resolve the plug-in binary path");
    }
    const std::filesystem::path output(argv[first + 1]);
    const auto name = utf8(binary.stem().wstring());
    if (!name) {
        return fail(name.error().message);
    }
    Module module;
    module.handle = LoadLibraryExW(binary.c_str(), nullptr,
                                   LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (module.handle == nullptr) {
        return fail("cannot load the plug-in binary", GetLastError());
    }
    const auto initialize = std::bit_cast<Module::Initialize>(GetProcAddress(module.handle, "InitDll"));
    module.finalize = std::bit_cast<Module::Finalize>(GetProcAddress(module.handle, "ExitDll"));
    if (initialize == nullptr || module.finalize == nullptr || !initialize()) {
        return fail("plug-in initialization failed");
    }
    module.initialized = true;
    const auto json = describe(module.handle, name.value());
    if (!json) {
        return fail(json.error().message);
    }
    if (matches(output, json.value())) {
        std::puts("keel-vst3-info: metadata matches the plug-in factory");
        return 0;
    }
    if (check) {
        return fail("moduleinfo.json is missing or stale; regenerate it with keel-vst3-info");
    }
    // Replace only after a complete write. Equal output above leaves the timestamp unchanged.
    auto temporary = output;
    temporary += L".tmp";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.write(json.value().data(), static_cast<std::streamsize>(json.value().size()));
        file.close();
        if (!file) {
            DeleteFileW(temporary.c_str());
            return fail("cannot write moduleinfo.json");
        }
    }
    if (!MoveFileExW(temporary.c_str(), output.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const auto code = GetLastError();
        DeleteFileW(temporary.c_str());
        return fail("cannot replace moduleinfo.json", code);
    }
    std::puts("keel-vst3-info: wrote moduleinfo.json from the plug-in factory");
    return 0;
}
