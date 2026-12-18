#include "pack.hpp"

#include "codec.hpp"

#include <keel/state/json_codec.hpp>
#include <keel/state/tree.hpp>

#include <algorithm>
#include <set>

#include <windows.h>

namespace keel::installer {
namespace {

[[nodiscard]] std::wstring windowsPath(std::string_view path) {
    std::wstring out = widen(path);
    std::replace(out.begin(), out.end(), L'/', L'\\');
    return out;
}

[[nodiscard]] Outcome readBytes(const std::wstring& path, std::vector<std::uint8_t>& bytes) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return systemFailure(L"Could not read " + path, GetLastError());
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || static_cast<std::uint64_t>(size.QuadPart) > kMaximumFileSize) {
        CloseHandle(file);
        return Outcome::failure(L"Could not read " + path + L": the installer takes files up to 1 GB.");
    }
    bytes.resize(static_cast<std::size_t>(size.QuadPart));
    std::size_t done = 0;
    while (done < bytes.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - done, std::size_t{1} << 30));
        DWORD read = 0;
        if (!ReadFile(file, bytes.data() + done, chunk, &read, nullptr) || read == 0) {
            const DWORD error = GetLastError();
            CloseHandle(file);
            return systemFailure(L"Could not read " + path, error);
        }
        done += read;
    }
    CloseHandle(file);
    return Outcome::success();
}

/// Every file under `folder`, as paths relative to it joined with '/', in a fixed order.
[[nodiscard]] Outcome listFolder(const std::wstring& folder, const std::string& prefix, std::vector<std::pair<std::wstring, std::string>>& out) {
    WIN32_FIND_DATAW data{};
    const HANDLE find = FindFirstFileW((folder + L"\\*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) {
        return systemFailure(L"Could not list " + folder, GetLastError());
    }
    std::vector<std::pair<std::wstring, bool>> entries;
    do {
        const std::wstring name = data.cFileName;
        if (name != L"." && name != L"..") {
            entries.emplace_back(name, (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
        }
    } while (FindNextFileW(find, &data));
    FindClose(find);
    std::sort(entries.begin(), entries.end());
    for (const auto& [name, directory] : entries) {
        const std::string relative = prefix + "/" + narrow(name);
        if (directory) {
            if (Outcome listed = listFolder(folder + L"\\" + name, relative, out); !listed.ok) {
                return listed;
            }
        } else {
            out.emplace_back(folder + L"\\" + name, relative);
        }
    }
    return Outcome::success();
}

[[nodiscard]] Outcome specError(const std::wstring& path, std::wstring_view what) {
    return Outcome::failure(L"The installer spec " + path + L" " + std::wstring(what));
}

} // namespace

Outcome readSpec(const std::wstring& path, PackSpec& spec) {
    std::vector<std::uint8_t> bytes;
    if (Outcome read = readBytes(path, bytes); !read.ok) {
        return read;
    }
    const base::Result<state::Tree> decoded = state::json::decode(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    if (!decoded.ok()) {
        return specError(path, L"is not valid JSON: " + widen(decoded.error().message));
    }
    const state::Tree& tree = decoded.value();
    if (tree.get<std::string>("format", std::string()) != "keel-installer-spec" || tree.get<std::int64_t>("formatVersion", 0) != 1) {
        return specError(path, L"is not a version 1 keel-installer-spec.");
    }
    PackSpec s;
    const state::Tree* product = tree.findChild("product");
    if (product == nullptr) {
        return specError(path, L"has no product.");
    }
    s.manifest.product.id = product->get<std::string>("id", std::string());
    s.manifest.product.name = product->get<std::string>("name", std::string());
    s.manifest.product.vendor = product->get<std::string>("vendor", std::string());
    s.manifest.product.version = product->get<std::string>("version", std::string());
    s.manifest.product.url = product->get<std::string>("url", std::string());
    if (s.manifest.product.id.empty() || s.manifest.product.name.empty() || s.manifest.product.vendor.empty() || s.manifest.product.version.empty()) {
        return specError(path, L"needs the product's id, name, vendor and version.");
    }
    const std::string license = tree.get<std::string>("license", std::string());
    if (!license.empty()) {
        std::vector<std::uint8_t> text;
        if (Outcome read = readBytes(windowsPath(license), text); !read.ok) {
            return read;
        }
        s.manifest.license.assign(reinterpret_cast<const char*>(text.data()), text.size());
        if (s.manifest.license.rfind("\xef\xbb\xbf", 0) == 0) {
            s.manifest.license.erase(0, 3); // a UTF-8 byte order mark
        }
    }
    s.stub = windowsPath(tree.get<std::string>("stub", std::string()));
    s.uninstaller = windowsPath(tree.get<std::string>("uninstaller", std::string()));
    if (s.uninstaller.empty()) {
        s.uninstaller = s.stub;
    }
    s.output = windowsPath(tree.get<std::string>("output", std::string()));
    s.compress = tree.get<bool>("compress", true);
    s.manifest.application = tree.get<std::string>("application", std::string());
    if (s.stub.empty() || s.output.empty()) {
        return specError(path, L"needs the stub and the output.");
    }
    const state::Array* components = tree.findArray("components");
    if (components == nullptr || components->empty()) {
        return specError(path, L"has no components.");
    }
    for (const state::Value& value : *components) {
        const state::Tree* entry = value.asTree();
        if (entry == nullptr) {
            return specError(path, L"has a component that is not an object.");
        }
        Component component;
        component.id = entry->get<std::string>("id", std::string());
        component.title = entry->get<std::string>("title", component.id);
        component.description = entry->get<std::string>("description", std::string());
        component.selectedByDefault = entry->get<bool>("default", true);
        component.required = entry->get<bool>("required", false);
        if (component.id.empty() || component.id == "core") {
            return specError(path, L"has a component without an id, or one named core, which the uninstaller's component uses.");
        }
        const auto index = static_cast<std::uint32_t>(s.manifest.components.size());
        s.manifest.components.push_back(std::move(component));
        const state::Array* files = entry->findArray("files");
        if (files == nullptr) {
            continue;
        }
        for (const state::Value& fileValue : *files) {
            const state::Tree* file = fileValue.asTree();
            if (file == nullptr) {
                return specError(path, L"has a file that is not an object.");
            }
            PackSource source;
            source.source = windowsPath(file->get<std::string>("source", std::string()));
            source.path = file->get<std::string>("path", std::string());
            source.component = index;
            const std::string root = file->get<std::string>("root", std::string());
            if (root == "vst3") {
                source.root = Root::Vst3;
            } else if (root == "clap") {
                source.root = Root::Clap;
            } else if (root == "product") {
                source.root = Root::Product;
            } else {
                return specError(path, L"names an unknown root: " + widen(root));
            }
            if (source.source.empty() || !isSafeRelativePath(source.path)) {
                return specError(path, L"has a file with no source or an unusable path: " + widen(source.path));
            }
            s.sources.push_back(std::move(source));
        }
    }
    const auto choices = std::count_if(s.manifest.components.begin(), s.manifest.components.end(),
                                       [](const Component& component) { return !component.required; });
    if (choices > 8) {
        return specError(path, L"offers more than eight components to choose from, more than the Setup program's page shows.");
    }
    spec = std::move(s);
    return Outcome::success();
}

Outcome pack(const PackSpec& spec, PackReport& report) {
    Manifest manifest = spec.manifest;
    manifest.files.clear();
    std::vector<std::vector<std::uint8_t>> stored;
    std::set<std::string> destinations;
    report = {};

    const auto add = [&](const std::wstring& source, Root root, const std::string& path, std::uint32_t component) -> Outcome {
        if (!isSafeRelativePath(path)) {
            return Outcome::failure(L"Unusable destination path: " + widen(path));
        }
        std::string key(1, static_cast<char>(root));
        for (const char c : path) {
            key.push_back(c >= 'a' && c <= 'z' ? static_cast<char>(c - ('a' - 'A')) : c);
        }
        if (!destinations.insert(key).second) {
            return Outcome::failure(L"Two files would be installed at " + widen(path));
        }
        std::vector<std::uint8_t> bytes;
        if (Outcome read = readBytes(source, bytes); !read.ok) {
            return read;
        }
        FileEntry entry;
        entry.component = component;
        entry.root = root;
        entry.path = path;
        entry.size = bytes.size();
        if (!sha256(bytes, entry.sha256)) {
            return Outcome::failure(L"Could not hash " + source);
        }
        std::vector<std::uint8_t> data;
        if (spec.compress && bytes.size() >= 256) {
            if (Outcome compressed = compress(bytes, data); !compressed.ok) {
                return compressed;
            }
        }
        if (!data.empty() && data.size() < bytes.size()) {
            entry.method = Method::Lzms;
        } else {
            data = std::move(bytes);
            entry.method = Method::Stored;
        }
        report.installedBytes += entry.size;
        manifest.files.push_back(std::move(entry));
        stored.push_back(std::move(data));
        ++report.files;
        return Outcome::success();
    };

    for (const PackSource& source : spec.sources) {
        const DWORD attributes = GetFileAttributesW(source.source.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            return systemFailure(L"Could not find " + source.source, GetLastError());
        }
        if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            std::vector<std::pair<std::wstring, std::string>> files;
            if (Outcome listed = listFolder(source.source, source.path, files); !listed.ok) {
                return listed;
            }
            for (const auto& [file, path] : files) {
                if (Outcome added = add(file, source.root, path, source.component); !added.ok) {
                    return added;
                }
            }
        } else if (Outcome added = add(source.source, source.root, source.path, source.component); !added.ok) {
            return added;
        }
    }

    if (!manifest.application.empty() &&
        std::none_of(manifest.files.begin(), manifest.files.end(), [&manifest](const FileEntry& file) {
            return file.root == Root::Product && file.path == manifest.application;
        })) {
        return Outcome::failure(L"The application " + widen(manifest.application) + L" is not among the files the product root receives.");
    }

    // The uninstaller: a component of its own that is always installed and never offered as a choice.
    Component core;
    core.id = "core";
    core.title = "Uninstaller";
    core.required = true;
    const auto coreIndex = static_cast<std::uint32_t>(manifest.components.size());
    manifest.components.push_back(core);
    manifest.uninstaller = narrow(folderName("Uninstall " + manifest.product.name + ".exe", L"Uninstall.exe"));
    if (Outcome added = add(spec.uninstaller, Root::Product, manifest.uninstaller, coreIndex); !added.ok) {
        return added;
    }

    std::vector<std::uint8_t> image;
    if (Outcome read = readBytes(spec.stub, image); !read.ok) {
        return read;
    }
    const std::vector<std::uint8_t> payload = buildPayload(manifest, stored);
    PayloadLocation location;
    location.offset = image.size();
    location.size = payload.size();
    if (!sha256(payload, location.sha256)) {
        return Outcome::failure(L"Could not hash the payload.");
    }
    image.insert(image.end(), payload.begin(), payload.end());
    const std::vector<std::uint8_t> trailer = encodeTrailer(location);
    image.insert(image.end(), trailer.begin(), trailer.end());
    report.payloadBytes = payload.size();

    // Read back as the Setup program will, before anything is written.
    PayloadLocation found;
    bool present = false;
    Manifest check;
    if (Outcome located = locatePayload(image, found, present); !located.ok || !present) {
        return Outcome::failure(L"The Setup program did not read back: " + located.message);
    }
    if (Outcome decoded = decodeManifest(std::span<const std::uint8_t>(image).subspan(static_cast<std::size_t>(found.offset), static_cast<std::size_t>(found.size)), check);
        !decoded.ok) {
        return Outcome::failure(L"The Setup program did not read back: " + decoded.message);
    }

    const std::wstring staged = spec.output + L".keel-new";
    const HANDLE file = CreateFileW(staged.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return systemFailure(L"Could not write " + staged, GetLastError());
    }
    std::size_t done = 0;
    while (done < image.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(image.size() - done, std::size_t{1} << 30));
        DWORD written = 0;
        if (!WriteFile(file, image.data() + done, chunk, &written, nullptr) || written != chunk) {
            const DWORD error = GetLastError();
            CloseHandle(file);
            DeleteFileW(staged.c_str());
            return systemFailure(L"Could not write " + staged, error);
        }
        done += written;
    }
    CloseHandle(file);
    if (!MoveFileExW(staged.c_str(), spec.output.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD error = GetLastError();
        DeleteFileW(staged.c_str());
        return systemFailure(L"Could not write " + spec.output, error);
    }
    return Outcome::success();
}

} // namespace keel::installer
