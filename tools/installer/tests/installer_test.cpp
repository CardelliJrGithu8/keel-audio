// The Windows installer (docs/INSTALLER.md): the payload format and its reader against damage, the
// trailer found before a signature, hashing and compression, the uninstall entry in a private hive, the
// install record, and the engine installing, upgrading, refusing a downgrade, handling a held file,
// rolling back and uninstalling under a test root - then the real programs, keel-pack and the Setup
// program, doing the same end to end. Nothing here touches the machine's folders or registry.

#include "codec.hpp"
#include "engine.hpp"
#include "payload.hpp"
#include "record.hpp"
#include "registry.hpp"
#include "text.hpp"

#include <keel/testing/test.hpp>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include <windows.h>

using namespace keel;
using namespace keel::installer;

namespace {

[[nodiscard]] std::vector<std::uint8_t> bytesOf(std::string_view text) { return std::vector<std::uint8_t>(text.begin(), text.end()); }

[[nodiscard]] std::vector<std::uint8_t> patterned(std::size_t size, std::uint32_t seed) {
    std::vector<std::uint8_t> out(size);
    std::uint32_t state = seed * 2654435761u + 1;
    for (std::size_t i = 0; i < size; ++i) {
        state = state * 1664525u + 1013904223u;
        out[i] = static_cast<std::uint8_t>((i % 64 < 48) ? (i / 7) & 0xff : state >> 24); // compressible, with noise
    }
    return out;
}

/// A fresh folder under the temporary folder, removed with everything in it when the rig goes.
class TempFolder {
public:
    TempFolder() {
        wchar_t temp[MAX_PATH + 1]{};
        const DWORD length = GetTempPathW(MAX_PATH + 1, temp);
        static int counter = 0;
        path = std::wstring(temp, length) + L"keel-installer-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++counter) + L"-" +
               std::to_wstring(GetTickCount64() % 100000);
        CreateDirectoryW(path.c_str(), nullptr);
    }
    ~TempFolder() { removeTree(path); }
    TempFolder(const TempFolder&) = delete;
    TempFolder& operator=(const TempFolder&) = delete;

    static void removeTree(const std::wstring& folder) {
        WIN32_FIND_DATAW data{};
        const HANDLE find = FindFirstFileW((folder + L"\\*").c_str(), &data);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                const std::wstring name = data.cFileName;
                if (name == L"." || name == L"..") {
                    continue;
                }
                const std::wstring child = folder + L"\\" + name;
                if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                    removeTree(child);
                } else {
                    SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                    DeleteFileW(child.c_str());
                }
            } while (FindNextFileW(find, &data));
            FindClose(find);
        }
        RemoveDirectoryW(folder.c_str());
    }

    std::wstring path;
};

[[nodiscard]] bool exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

[[nodiscard]] std::string readText(const std::wstring& path) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return {};
    }
    std::string text(static_cast<std::size_t>(GetFileSize(file, nullptr)), '\0');
    DWORD read = 0;
    if (!text.empty()) {
        ReadFile(file, text.data(), static_cast<DWORD>(text.size()), &read, nullptr);
    }
    CloseHandle(file);
    return text;
}

void writeBytes(const std::wstring& path, std::span<const std::uint8_t> bytes) {
    const std::size_t slash = path.find_last_of(L'\\');
    for (std::size_t at = path.find(L'\\', 3); at != std::wstring::npos && at <= slash; at = path.find(L'\\', at + 1)) {
        CreateDirectoryW(path.substr(0, at).c_str(), nullptr);
    }
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD written = 0;
    if (!bytes.empty()) {
        WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    }
    CloseHandle(file);
}

struct Fixture {
    Manifest manifest;
    std::vector<std::vector<std::uint8_t>> data;
    std::vector<std::uint8_t> payload;
};

/// A product with a VST3 bundle, a CLAP file and an application in optional components, and the
/// uninstaller in the required one. `version` and the file contents vary per test.
[[nodiscard]] Fixture product(std::string version, std::string vst3, std::string clap, bool withClap = true) {
    Fixture f;
    f.manifest.product = {"com.cardelli-test.keel-test", "Keel Test", "Cardelli Test", std::move(version), "https://example.invalid"};
    f.manifest.components = {{"plugins", "Plug-ins", "VST3 and CLAP", true, false},
                             {"app", "Application", "The standalone application", true, false},
                             {"core", "Uninstaller", "", true, true}};
    const auto file = [&f](std::uint32_t component, Root root, std::string path, std::vector<std::uint8_t> bytes) {
        FileEntry entry;
        entry.component = component;
        entry.root = root;
        entry.path = std::move(path);
        entry.size = bytes.size();
        static_cast<void>(sha256(bytes, entry.sha256));
        f.manifest.files.push_back(std::move(entry));
        f.data.push_back(std::move(bytes));
    };
    file(0, Root::Vst3, "Keel Test.vst3/Contents/x86_64-win/Keel Test.vst3", bytesOf(vst3));
    file(0, Root::Vst3, "Keel Test.vst3/Contents/Resources/moduleinfo.json", bytesOf("{}"));
    if (withClap) {
        file(0, Root::Clap, "Keel Test.clap", bytesOf(clap));
    }
    file(1, Root::Product, "keel-test.exe", bytesOf("application"));
    file(2, Root::Product, "Uninstall Keel Test.exe", bytesOf("uninstaller"));
    f.manifest.application = "keel-test.exe";
    f.manifest.uninstaller = "Uninstall Keel Test.exe";
    f.payload = buildPayload(f.manifest, f.data);
    return f;
}

class Answering final : public Observer {
public:
    InUse fileInUse(std::wstring_view path) override {
        ++questions;
        lastPath = std::wstring(path);
        if (onQuestion) {
            onQuestion();
        }
        return answer;
    }
    InUse answer = InUse::Cancel;
    int questions = 0;
    std::wstring lastPath;
    void (*onQuestion)() = nullptr;
};

HANDLE gHeld = INVALID_HANDLE_VALUE;

} // namespace

KEEL_TEST(installer_paths_names_and_versions) {
    KEEL_CHECK(isSafeRelativePath("Keel Test.vst3/Contents/x86_64-win/Keel Test.vst3"));
    KEEL_CHECK(isSafeRelativePath("Uninstall Keel Test.exe"));
    KEEL_CHECK(isSafeRelativePath("Keel Metadata \xce\xa9.vst3"));
    for (const char* bad : {"", "/a", "a/", "a//b", "a/../b", "./a", "..", "C:/x", "a\\b", "a*b", "NUL", "nul.txt", "COM1", "lpt9.dll", "a./b", "a /b",
                            "x\x01y"}) {
        KEEL_CHECK_FALSE(isSafeRelativePath(bad));
    }
    KEEL_CHECK(folderName("Cardelli Plugins", L"x") == L"Cardelli Plugins");
    KEEL_CHECK(folderName("A:B?", L"x") == L"A_B_");
    KEEL_CHECK(folderName("  ...  ", L"fallback") == L"fallback");
    KEEL_CHECK(folderName("con", L"fallback") == L"fallback");
    KEEL_CHECK(compareVersions("1.10.0", "1.9.2") > 0);
    KEEL_CHECK(compareVersions("1.0", "1.0.0") == 0);
    KEEL_CHECK(compareVersions("1.02", "1.2") == 0);
    KEEL_CHECK(compareVersions("0.9", "1.0") < 0);
    KEEL_CHECK(compareVersions("1.0.1", "1.0") > 0);
    Digest digest{};
    for (std::size_t i = 0; i < digest.size(); ++i) {
        digest[i] = static_cast<std::uint8_t>(i * 37);
    }
    Digest back{};
    KEEL_CHECK(parseHex(hexOf(digest), back) && back == digest);
    KEEL_CHECK_FALSE(parseHex("12", back));
    KEEL_CHECK(samePath(L"C:\\Program Files\\VST3\\", L"c:\\program files\\vst3"));
}

KEEL_TEST(installer_manifest_round_trips_and_refuses_damage) {
    Fixture f = product("1.0.0", "vst3", "clap");
    Manifest decoded;
    KEEL_REQUIRE(decodeManifest(f.payload, decoded).ok);
    KEEL_CHECK(decoded.product.id == f.manifest.product.id);
    KEEL_CHECK(decoded.product.version == "1.0.0");
    KEEL_CHECK_EQ(decoded.components.size(), std::size_t{3});
    KEEL_CHECK(decoded.components[2].required);
    KEEL_CHECK_EQ(decoded.files.size(), f.manifest.files.size());
    KEEL_CHECK(decoded.files[0].path == f.manifest.files[0].path);
    KEEL_CHECK(decoded.files[0].sha256 == f.manifest.files[0].sha256);
    KEEL_CHECK(decoded.uninstaller == "Uninstall Keel Test.exe");

    std::vector<std::uint8_t> damaged = f.payload;
    damaged[0] = 'X';
    KEEL_CHECK_FALSE(decodeManifest(damaged, decoded).ok);
    damaged = f.payload;
    damaged.pop_back(); // the last file's data runs past the end
    KEEL_CHECK_FALSE(decodeManifest(damaged, decoded).ok);
    damaged.assign(f.payload.begin(), f.payload.begin() + 20);
    KEEL_CHECK_FALSE(decodeManifest(damaged, decoded).ok);

    const auto refused = [](Fixture variant) {
        variant.payload = buildPayload(variant.manifest, variant.data);
        Manifest out;
        return !decodeManifest(variant.payload, out).ok;
    };
    Fixture unsafe = product("1.0.0", "a", "b");
    unsafe.manifest.files[0].path = "../escape.dll";
    KEEL_CHECK(refused(unsafe));
    Fixture twice = product("1.0.0", "a", "b");
    twice.manifest.files[1].path = twice.manifest.files[0].path;
    KEEL_CHECK(refused(twice));
    Fixture noUninstaller = product("1.0.0", "a", "b");
    noUninstaller.manifest.uninstaller = "missing.exe";
    KEEL_CHECK(refused(noUninstaller));
    Fixture optionalUninstaller = product("1.0.0", "a", "b");
    optionalUninstaller.manifest.files.back().component = 1; // not in a required component
    KEEL_CHECK(refused(optionalUninstaller));
    Fixture badComponent = product("1.0.0", "a", "b");
    badComponent.manifest.files[0].component = 9;
    KEEL_CHECK(refused(badComponent));
}

KEEL_TEST(installer_finds_the_payload_before_a_signature) {
    // A minimal PE32+ header: enough for the reader to find the security directory.
    std::vector<std::uint8_t> image(512, 0);
    image[0] = 'M';
    image[1] = 'Z';
    image[0x3c] = 0x80;
    image[0x80] = 'P';
    image[0x81] = 'E';
    const std::size_t optional = 0x80 + 24;
    image[optional] = 0x0b;
    image[optional + 1] = 0x02;
    image[optional + 108] = 16;
    const std::size_t security = optional + 112 + 4 * 8;
    const Fixture f = product("1.0.0", "vst3", "clap");
    PayloadLocation location;
    location.offset = image.size();
    location.size = f.payload.size();
    KEEL_REQUIRE(sha256(f.payload, location.sha256));
    std::vector<std::uint8_t> installer = image;
    installer.insert(installer.end(), f.payload.begin(), f.payload.end());
    const std::vector<std::uint8_t> trailer = encodeTrailer(location);
    installer.insert(installer.end(), trailer.begin(), trailer.end());

    PayloadLocation found;
    bool present = false;
    KEEL_CHECK(locatePayload(installer, found, present).ok);
    KEEL_CHECK(present);
    KEEL_CHECK_EQ(found.offset, location.offset);
    KEEL_CHECK_EQ(found.size, location.size);
    KEEL_CHECK(found.sha256 == location.sha256);

    // Signed: padding to eight bytes, then the certificate table the security directory points at.
    std::vector<std::uint8_t> signedInstaller = installer;
    while (signedInstaller.size() % 8 != 0) {
        signedInstaller.push_back(0);
    }
    const auto tableOffset = static_cast<std::uint32_t>(signedInstaller.size());
    signedInstaller.insert(signedInstaller.end(), 64, 0x5a);
    std::memcpy(signedInstaller.data() + security, &tableOffset, 4);
    const std::uint32_t tableSize = 64;
    std::memcpy(signedInstaller.data() + security + 4, &tableSize, 4);
    PayloadLocation foundSigned;
    KEEL_CHECK(locatePayload(signedInstaller, foundSigned, present).ok);
    KEEL_CHECK(present && foundSigned.offset == location.offset && foundSigned.size == location.size);

    // A program without a trailer is the uninstaller; a trailer that does not check out is damage.
    KEEL_CHECK_FALSE(locatePayload(image, found, present).ok);
    KEEL_CHECK_FALSE(present);
    std::vector<std::uint8_t> broken = installer;
    broken[broken.size() - kTrailerSize] = 0xff; // the payload's offset
    broken[broken.size() - kTrailerSize + 7] = 0x7f;
    KEEL_CHECK_FALSE(locatePayload(broken, found, present).ok);
    KEEL_CHECK(present);
}

KEEL_TEST(installer_hashes_and_compresses) {
    Digest digest{};
    KEEL_REQUIRE(sha256(bytesOf("abc"), digest));
    KEEL_CHECK(hexOf(digest) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const std::vector<std::uint8_t> big = patterned(3u << 20, 7);
    Digest whole{};
    KEEL_REQUIRE(sha256(big, whole));
    Sha256 pieces;
    KEEL_REQUIRE(pieces.update(std::span(big).subspan(0, 1000)) && pieces.update(std::span(big).subspan(1000)));
    Digest incremental{};
    KEEL_REQUIRE(pieces.finish(incremental));
    KEEL_CHECK(incremental == whole);

    std::vector<std::uint8_t> packed;
    KEEL_REQUIRE(compress(big, packed).ok);
    KEEL_CHECK(packed.size() < big.size());
    std::vector<std::uint8_t> unpacked;
    KEEL_REQUIRE(decompress(packed, big.size(), unpacked).ok);
    KEEL_CHECK(unpacked == big);
    KEEL_CHECK_FALSE(decompress(packed, big.size() - 1, unpacked).ok);
    std::vector<std::uint8_t> corrupt = packed;
    for (std::size_t i = corrupt.size() / 3; i < corrupt.size() / 3 + 64 && i < corrupt.size(); ++i) {
        corrupt[i] ^= 0xa5;
    }
    const bool rejected = !decompress(corrupt, big.size(), unpacked).ok || unpacked != big;
    KEEL_CHECK(rejected);
}

KEEL_TEST(installer_writes_and_removes_an_uninstall_entry) {
    TempFolder folder;
    Registry registry;
    KEEL_REQUIRE(Registry::openHive(folder.path + L"\\registry.hive", registry).ok);
    UninstallEntry entry;
    entry.displayName = L"Keel Test";
    entry.displayVersion = L"1.2.3";
    entry.publisher = L"Cardelli Test";
    entry.installLocation = L"C:\\Program Files\\Cardelli Test\\Keel Test";
    entry.uninstallString = L"\"C:\\Program Files\\Cardelli Test\\Keel Test\\Uninstall Keel Test.exe\"";
    entry.estimatedSizeKb = 4321;
    KEEL_REQUIRE(registry.write("com.cardelli-test.keel-test", entry).ok);
    UninstallEntry read;
    bool found = false;
    KEEL_REQUIRE(registry.read("com.cardelli-test.keel-test", read, found).ok);
    KEEL_CHECK(found);
    KEEL_CHECK(read.displayVersion == L"1.2.3");
    KEEL_CHECK(read.installLocation == entry.installLocation);
    KEEL_CHECK_EQ(read.estimatedSizeKb, 4321u);
    KEEL_REQUIRE(registry.remove("com.cardelli-test.keel-test").ok);
    KEEL_REQUIRE(registry.read("com.cardelli-test.keel-test", read, found).ok);
    KEEL_CHECK_FALSE(found);
    KEEL_CHECK(registry.remove("com.cardelli-test.keel-test").ok); // already gone is gone
    KEEL_CHECK(uninstallKeyName("a\\b") == L"a_b");
}

KEEL_TEST(installer_record_round_trips_and_is_strict) {
    InstallRecord record;
    record.productId = "com.cardelli-test.keel-test";
    record.productName = "Keel Test";
    record.vendor = "Cardelli Test";
    record.version = "1.0.0";
    record.vst3Root = L"C:\\Program Files\\Common Files\\VST3";
    record.clapRoot = L"C:\\Program Files\\Common Files\\CLAP";
    record.productRoot = L"C:\\Program Files\\Cardelli Test\\Keel Test";
    RecordFile file;
    file.root = Root::Vst3;
    file.size = 12;
    file.path = "Keel Test.vst3/Contents/x86_64-win/Keel Test.vst3";
    file.sha256[0] = 0xab;
    record.files.push_back(file);
    record.createdDirectories.push_back(L"C:\\Program Files\\Cardelli Test");
    record.shortcut = L"C:\\ProgramData\\Microsoft\\Windows\\Start Menu\\Programs\\Cardelli Test\\Keel Test.lnk";
    const std::string text = encodeRecord(record);
    InstallRecord back;
    KEEL_REQUIRE(decodeRecord(text, back).ok);
    KEEL_CHECK(back.productId == record.productId);
    KEEL_CHECK(back.vst3Root == record.vst3Root);
    KEEL_CHECK_EQ(back.files.size(), std::size_t{1});
    KEEL_CHECK(back.files[0].path == file.path);
    KEEL_CHECK(back.files[0].sha256 == file.sha256);
    KEEL_CHECK(back.pathOf(back.files[0]) == L"C:\\Program Files\\Common Files\\VST3\\Keel Test.vst3\\Contents\\x86_64-win\\Keel Test.vst3");
    KEEL_CHECK(back.shortcut == record.shortcut);

    // A record without a plug-in root encodes to a text that decodes again: the installer fuzz target's
    // first finding was an empty root line written and then refused.
    InstallRecord productOnly = back;
    productOnly.vst3Root.clear();
    productOnly.clapRoot.clear();
    productOnly.files.clear();
    InstallRecord reread;
    KEEL_CHECK(decodeRecord(encodeRecord(productOnly), reread).ok);
    KEEL_CHECK(encodeRecord(reread) == encodeRecord(productOnly));

    KEEL_CHECK_FALSE(decodeRecord("product x\n", back).ok);                       // no header
    KEEL_CHECK_FALSE(decodeRecord(text + "surprise here\n", back).ok);             // an unknown line
    KEEL_CHECK_FALSE(decodeRecord(text + "root vst3 relative\\path\n", back).ok);  // a root that is not absolute
    std::string escaping = text;
    escaping.replace(escaping.find("Keel Test.vst3/Contents"), 4, "../x");
    KEEL_CHECK_FALSE(decodeRecord(escaping, back).ok);                             // a file path that escapes its root
}

KEEL_TEST(installer_installs_upgrades_and_uninstalls_under_a_test_root) {
    TempFolder root;
    const Environment environment = Environment::underRoot(root.path);
    Log log(root.path + L"\\test.log");
    Observer quiet;

    const Fixture v1 = product("1.0.0", "vst3-v1", "clap-v1");
    EngineResult first = install(environment, v1.manifest, v1.payload, {}, false, quiet, log);
    KEEL_REQUIRE(first.outcome.ok);
    const std::wstring productDirectory = environment.productDirectory(v1.manifest.product);
    const std::wstring vst3 = environment.vst3Root + L"\\Keel Test.vst3\\Contents\\x86_64-win\\Keel Test.vst3";
    const std::wstring clap = environment.clapRoot + L"\\Keel Test.clap";
    KEEL_CHECK(productDirectory == root.path + L"\\Program Files\\Cardelli Test\\Keel Test");
    KEEL_CHECK(readText(vst3) == "vst3-v1");
    KEEL_CHECK(readText(clap) == "clap-v1");
    KEEL_CHECK(readText(productDirectory + L"\\keel-test.exe") == "application");
    KEEL_CHECK(exists(productDirectory + L"\\" + kRecordFileName));
    KEEL_CHECK(exists(environment.startMenu + L"\\Cardelli Test\\Keel Test.lnk"));
    {
        Registry registry;
        KEEL_REQUIRE(environment.openRegistry(registry).ok);
        UninstallEntry entry;
        bool found = false;
        KEEL_REQUIRE(registry.read(v1.manifest.product.id, entry, found).ok);
        KEEL_CHECK(found);
        KEEL_CHECK(entry.displayVersion == L"1.0.0");
        KEEL_CHECK(samePath(entry.installLocation, productDirectory));
        KEEL_CHECK(entry.quietUninstallString.find(L"/quiet") != std::wstring::npos);
    }
    writeBytes(productDirectory + L"\\my notes.txt", bytesOf("a person's own file"));

    // An upgrade replaces what changed and removes what the new version no longer has.
    const Fixture v2 = product("1.1.0", "vst3-v2", "", false);
    KEEL_REQUIRE(install(environment, v2.manifest, v2.payload, {}, false, quiet, log).outcome.ok);
    KEEL_CHECK(readText(vst3) == "vst3-v2");
    KEEL_CHECK_FALSE(exists(clap));
    KEEL_CHECK_FALSE(exists(vst3 + L".keel-old"));
    InstallRecord record;
    KEEL_REQUIRE(readRecord(productDirectory, record).ok);
    KEEL_CHECK(record.version == "1.1.0");
    KEEL_CHECK_EQ(record.files.size(), v2.manifest.files.size());

    // A downgrade is refused unless asked for, and changes nothing.
    EngineResult older = install(environment, v1.manifest, v1.payload, {}, false, quiet, log);
    KEEL_CHECK(older.newerInstalled);
    KEEL_CHECK_FALSE(older.outcome.ok);
    KEEL_CHECK(readText(vst3) == "vst3-v2");
    KEEL_CHECK(install(environment, v1.manifest, v1.payload, {}, true, quiet, log).outcome.ok);
    KEEL_CHECK(readText(vst3) == "vst3-v1");
    KEEL_REQUIRE(install(environment, v2.manifest, v2.payload, {}, false, quiet, log).outcome.ok);

    // A file a running program holds, after three files are already in place: cancelling puts the
    // replaced files back and removes the new one.
    const std::wstring application = productDirectory + L"\\keel-test.exe";
    gHeld = CreateFileW(application.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    KEEL_REQUIRE(gHeld != INVALID_HANDLE_VALUE);
    const Fixture v3 = product("1.2.0", "vst3-v3", "clap-v3");
    Answering cancel;
    EngineResult held = install(environment, v3.manifest, v3.payload, {}, false, cancel, log);
    KEEL_CHECK(held.cancelled);
    KEEL_CHECK_FALSE(held.outcome.ok);
    KEEL_CHECK_EQ(cancel.questions, 1);
    KEEL_CHECK(cancel.lastPath == application);
    KEEL_CHECK(readText(vst3) == "vst3-v2");
    KEEL_CHECK_FALSE(exists(clap));
    KEEL_CHECK_FALSE(exists(environment.clapRoot)); // the folder rolled back with its file
    KEEL_CHECK_FALSE(exists(vst3 + L".keel-old"));
    KEEL_CHECK_FALSE(exists(application + L".keel-new"));
    KEEL_REQUIRE(readRecord(productDirectory, record).ok);
    KEEL_CHECK(record.version == "1.1.0");

    // The person closes the host and retries.
    Answering retry;
    retry.answer = InUse::Retry;
    retry.onQuestion = [] {
        CloseHandle(gHeld);
        gHeld = INVALID_HANDLE_VALUE;
    };
    KEEL_REQUIRE(install(environment, v3.manifest, v3.payload, {}, false, retry, log).outcome.ok);
    KEEL_CHECK_EQ(retry.questions, 1);
    KEEL_CHECK(readText(vst3) == "vst3-v3");
    KEEL_CHECK(readText(clap) == "clap-v3");

    // Damaged data never reaches a destination.
    Fixture v4 = product("1.3.0", "vst3-v4", "clap-v4");
    v4.payload[static_cast<std::size_t>(v4.manifest.files[0].offset)] ^= 0x20;
    EngineResult damaged = install(environment, v4.manifest, v4.payload, {}, false, quiet, log);
    KEEL_CHECK_FALSE(damaged.outcome.ok);
    KEEL_CHECK(damaged.outcome.message.find(L"damaged") != std::wstring::npos);
    KEEL_CHECK(readText(vst3) == "vst3-v3");

    // Installing only some components removes the others.
    std::vector<bool> pluginsOnly = {true, false, true};
    KEEL_REQUIRE(install(environment, v3.manifest, v3.payload, pluginsOnly, false, quiet, log).outcome.ok);
    KEEL_CHECK_FALSE(exists(productDirectory + L"\\keel-test.exe"));
    KEEL_CHECK_FALSE(exists(environment.startMenu + L"\\Cardelli Test\\Keel Test.lnk"));
    KEEL_CHECK(exists(productDirectory + L"\\Uninstall Keel Test.exe"));

    // Uninstalling removes what the record lists and nothing else.
    EngineResult removed = uninstall(environment, productDirectory, quiet, log);
    KEEL_REQUIRE(removed.outcome.ok);
    KEEL_CHECK_FALSE(exists(vst3));
    KEEL_CHECK_FALSE(exists(environment.vst3Root + L"\\Keel Test.vst3"));
    KEEL_CHECK_FALSE(exists(clap));
    KEEL_CHECK_FALSE(exists(productDirectory + L"\\" + kRecordFileName));
    KEEL_CHECK(readText(productDirectory + L"\\my notes.txt") == "a person's own file");
    {
        Registry registry;
        KEEL_REQUIRE(environment.openRegistry(registry).ok);
        UninstallEntry entry;
        bool found = true;
        KEEL_REQUIRE(registry.read(v1.manifest.product.id, entry, found).ok);
        KEEL_CHECK_FALSE(found);
    }
    KEEL_CHECK_FALSE(uninstall(environment, productDirectory, quiet, log).outcome.ok); // nothing left to uninstall
}

KEEL_TEST(installer_refuses_a_record_that_names_other_folders) {
    TempFolder root;
    const Environment environment = Environment::underRoot(root.path);
    Log log;
    Observer quiet;
    const Fixture f = product("1.0.0", "vst3", "clap");
    KEEL_REQUIRE(install(environment, f.manifest, f.payload, {}, false, quiet, log).outcome.ok);
    const std::wstring productDirectory = environment.productDirectory(f.manifest.product);
    InstallRecord record;
    KEEL_REQUIRE(readRecord(productDirectory, record).ok);
    // A record pointing its plug-in root somewhere else must not be trusted with deletions.
    const std::wstring elsewhere = root.path + L"\\Elsewhere";
    writeBytes(elsewhere + L"\\Keel Test.clap", bytesOf("not ours"));
    record.clapRoot = elsewhere;
    const std::string text = encodeRecord(record);
    writeBytes(productDirectory + L"\\" + kRecordFileName, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
    EngineResult refused = uninstall(environment, productDirectory, quiet, log);
    KEEL_CHECK_FALSE(refused.outcome.ok);
    KEEL_CHECK(readText(elsewhere + L"\\Keel Test.clap") == "not ours");
    KEEL_CHECK(exists(environment.clapRoot + L"\\Keel Test.clap"));
}

#if defined(KEEL_INSTALLER_STUB_PATH) && defined(KEEL_PACK_PATH)
namespace {

[[nodiscard]] DWORD runProgram(const std::wstring& program, const std::wstring& arguments) {
    std::wstring command = L"\"" + program + L"\" " + arguments;
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) {
        return 0xffffffffu;
    }
    WaitForSingleObject(process.hProcess, 120000);
    DWORD code = 0xfffffffeu;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return code;
}

/// A path the way a shell script writes it; the programs must make it Windows' own.
[[nodiscard]] std::wstring forwardSlashes(std::wstring path) {
    std::replace(path.begin(), path.end(), L'\\', L'/');
    return path;
}

[[nodiscard]] std::string jsonPath(const std::wstring& path) {
    std::string out = narrow(path);
    for (char& c : out) {
        if (c == '\\') {
            c = '/';
        }
    }
    return out;
}

} // namespace

KEEL_TEST(installer_programs_install_and_uninstall_end_to_end) {
    const std::wstring stub = widen(KEEL_INSTALLER_STUB_PATH);
    const std::wstring packer = widen(KEEL_PACK_PATH);
    KEEL_REQUIRE(exists(stub) && exists(packer));
    TempFolder work;
    const std::wstring sources = work.path + L"\\sources";
    writeBytes(sources + L"\\Keel E2E.vst3\\Contents\\x86_64-win\\Keel E2E.vst3", patterned(300000, 3));
    writeBytes(sources + L"\\Keel E2E.vst3\\Contents\\Resources\\moduleinfo.json", bytesOf("{\"Name\": \"Keel E2E\"}"));
    writeBytes(sources + L"\\Keel E2E.clap", patterned(200000, 4));
    writeBytes(sources + L"\\keel-e2e.exe", patterned(100000, 5));
    writeBytes(sources + L"\\EULA.txt", bytesOf("Terms.\nMore terms."));
    const std::wstring setup = work.path + L"\\Keel E2E-1.0.0-Setup.exe";
    const std::string spec = std::string("{\"format\": \"keel-installer-spec\", \"formatVersion\": 1,\n") +
                             "\"product\": {\"id\": \"com.cardelli-test.e2e\", \"name\": \"Keel E2E\", \"vendor\": \"Cardelli Test\", \"version\": \"1.0.0\", \"url\": \"\"},\n" +
                             "\"license\": \"" + jsonPath(sources + L"\\EULA.txt") + "\",\n" +
                             "\"stub\": \"" + jsonPath(stub) + "\",\n" +
                             "\"output\": \"" + jsonPath(setup) + "\",\n" +
                             "\"application\": \"keel-e2e.exe\",\n" +
                             "\"components\": [\n" +
                             " {\"id\": \"vst3\", \"title\": \"VST3 plug-in\", \"files\": [{\"source\": \"" + jsonPath(sources + L"\\Keel E2E.vst3") + "\", \"root\": \"vst3\", \"path\": \"Keel E2E.vst3\"}]},\n" +
                             " {\"id\": \"clap\", \"title\": \"CLAP plug-in\", \"files\": [{\"source\": \"" + jsonPath(sources + L"\\Keel E2E.clap") + "\", \"root\": \"clap\", \"path\": \"Keel E2E.clap\"}]},\n" +
                             " {\"id\": \"app\", \"title\": \"Application\", \"files\": [{\"source\": \"" + jsonPath(sources + L"\\keel-e2e.exe") + "\", \"root\": \"product\", \"path\": \"keel-e2e.exe\"}]}\n" +
                             "]}\n";
    writeBytes(work.path + L"\\spec.json", bytesOf(spec));
    KEEL_REQUIRE_EQ(runProgram(packer, L"\"" + work.path + L"\\spec.json\""), 0u);
    KEEL_REQUIRE(exists(setup));

    const std::wstring root = work.path + L"\\root";
    const Environment environment = Environment::underRoot(root);
    const std::wstring productDirectory = root + L"\\Program Files\\Cardelli Test\\Keel E2E";
    KEEL_CHECK_EQ(runProgram(setup, L"/quiet \"/root=" + forwardSlashes(root) + L"/\""), 0u);
    KEEL_CHECK(exists(environment.vst3Root + L"\\Keel E2E.vst3\\Contents\\x86_64-win\\Keel E2E.vst3"));
    KEEL_CHECK(exists(environment.clapRoot + L"\\Keel E2E.clap"));
    KEEL_CHECK(exists(productDirectory + L"\\keel-e2e.exe"));
    KEEL_CHECK(exists(productDirectory + L"\\Uninstall Keel E2E.exe"));
    KEEL_CHECK(exists(productDirectory + L"\\" + kRecordFileName));
    KEEL_CHECK(exists(root + L"\\Keel E2E install.log")); // opened before anything had created the root

    // The same version again with the VST3 component only.
    KEEL_CHECK_EQ(runProgram(setup, L"/quiet /components=vst3 \"/root=" + root + L"\""), 0u);
    KEEL_CHECK_FALSE(exists(environment.clapRoot + L"\\Keel E2E.clap"));
    KEEL_CHECK_FALSE(exists(productDirectory + L"\\keel-e2e.exe"));
    KEEL_CHECK_EQ(runProgram(setup, L"/quiet /components=bogus \"/root=" + root + L"\""), 87u);

    // The installed uninstaller, run from a copy so its own file can go too.
    const std::wstring copy = work.path + L"\\uninstall-copy.exe";
    KEEL_REQUIRE(CopyFileW((productDirectory + L"\\Uninstall Keel E2E.exe").c_str(), copy.c_str(), FALSE));
    KEEL_CHECK_EQ(runProgram(copy, L"/quiet \"/root=" + forwardSlashes(root) + L"\" \"/from=" + forwardSlashes(productDirectory) + L"\""), 0u);
    KEEL_CHECK_FALSE(exists(environment.vst3Root + L"\\Keel E2E.vst3"));
    KEEL_CHECK_FALSE(exists(productDirectory));
}
#endif
