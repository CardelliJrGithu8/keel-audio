// Compressed audio through the operating system's codecs (docs/AUDIO_FILES.md, "Compressed audio
// through the operating system"). On every platform: the four compressed containers sniffed from their
// first bytes, garbage still Unknown, none of them ever decoded from memory, and FLAC behind an ID3v2
// tag. On Windows: what Media Foundation's own encoders write - AAC in MPEG-4 and in ADTS, WMA, and
// MP3 where this Windows has that encoder - decoded and held against the stereo tone that went in;
// cut files, the limits, a name outside ASCII, a name that lies, an ID3v2 tag in front, the caller's
// COM apartment, and a Windows without Media Foundation, stood in for.
//
// Every file is written at run time, so the suite carries no binary fixtures. The encoders are loaded
// at run time as the decoder is, so this executable links no Media Foundation import library: a
// library that began to import one would fail this link.

#include "containers.hpp"

#include <keel/audiofile/reader.hpp>
#include <keel/base/file.hpp>
#include <keel/base/memory.hpp>
#include <keel/base/path.hpp>
#include <keel/base/platform.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if KEEL_OS_WINDOWS
#include <bit>

#include <windows.h>
#include <objbase.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#endif

using namespace keel;
using namespace keel::audiofile;

namespace {

namespace fs = std::filesystem;

using Bytes = std::vector<std::byte>;

void put(Bytes& out, std::uint8_t value) {
    out.push_back(static_cast<std::byte>(value));
}

void putText(Bytes& out, const char* text) {
    for (; *text != '\0'; ++text) {
        put(out, static_cast<std::uint8_t>(*text));
    }
}

void putZeros(Bytes& out, std::size_t count) {
    out.insert(out.end(), count, std::byte{0});
}

std::span<const std::byte> span(const Bytes& bytes) {
    return std::span<const std::byte>(bytes);
}

/// An ID3v2 tag header (version 2.`major`) for a body of `bodyBytes`, then the body, all zeros.
void putId3(Bytes& out, std::uint32_t bodyBytes, std::uint8_t major = 3) {
    putText(out, "ID3");
    put(out, major);
    put(out, 0); // revision
    put(out, 0); // flags
    for (int shift = 21; shift >= 0; shift -= 7) {
        put(out, static_cast<std::uint8_t>((bodyBytes >> shift) & 0x7Fu)); // syncsafe: seven bits a byte
    }
    putZeros(out, bodyBytes);
}

/// MPEG-1 layer III frames at 128 kbit/s and 44.1 kHz, no CRC: FF FB 90 00, and 417 bytes each
/// (144 * 128000 / 44100, rounded down, no padding). The audio in them is silence's worth of zeros.
void putMp3Frames(Bytes& out, int count) {
    for (int i = 0; i < count; ++i) {
        put(out, 0xFF);
        put(out, 0xFB);
        put(out, 0x90);
        put(out, 0x00);
        putZeros(out, 417 - 4);
    }
}

/// ADTS frames of `frameBytes` each: AAC-LC, 44.1 kHz (index 4), two channels, no CRC. After the
/// sync: the profile, the rate index and the channels' top bit; the channels' low bits and the 13-bit
/// frame length across three bytes; a buffer fullness of 0x7FF (variable bitrate); one raw block.
void putAdtsFrames(Bytes& out, int count, std::uint32_t frameBytes = 200) {
    for (int i = 0; i < count; ++i) {
        put(out, 0xFF);
        put(out, 0xF1);
        put(out, 0x50);
        put(out, static_cast<std::uint8_t>(0x80u | ((frameBytes >> 11) & 3u)));
        put(out, static_cast<std::uint8_t>((frameBytes >> 3) & 0xFFu));
        put(out, static_cast<std::uint8_t>(((frameBytes & 7u) << 5) | 0x1Fu));
        put(out, 0xFC);
        putZeros(out, frameBytes - 7);
    }
}

/// An MPEG-4 file's first box: `ftyp`, major brand M4A, minor version 0, two compatible brands.
void putFtyp(Bytes& out) {
    const std::uint8_t size[4] = {0, 0, 0, 24};
    for (std::uint8_t b : size) {
        put(out, b);
    }
    putText(out, "ftypM4A ");
    putZeros(out, 4);
    putText(out, "M4A mp42");
}

/// The ASF header object's GUID as a .wma file begins with it, then zeros for the rest of the object.
void putAsf(Bytes& out) {
    const std::uint8_t guid[16] = {0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
                                   0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C};
    for (std::uint8_t b : guid) {
        put(out, b);
    }
    putZeros(out, 14);
}

/// A deterministic byte source for garbage: the same bytes on every run and every machine.
class Garbage {
public:
    explicit Garbage(std::uint32_t seed) noexcept : state_(seed) {}
    [[nodiscard]] std::uint8_t next() noexcept {
        state_ = state_ * 1664525u + 1013904223u;
        return static_cast<std::uint8_t>(state_ >> 24);
    }
    [[nodiscard]] Bytes bytes(std::size_t count) {
        Bytes out;
        out.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            put(out, next());
        }
        return out;
    }

private:
    std::uint32_t state_;
};

[[nodiscard]] const char* nameOf(Container container) {
    switch (container) {
    case Container::Unknown:
        return "Unknown";
    case Container::Wave:
        return "Wave";
    case Container::Aiff:
        return "Aiff";
    case Container::Flac:
        return "Flac";
    case Container::Mp3:
        return "Mp3";
    case Container::Adts:
        return "Adts";
    case Container::Mpeg4:
        return "Mpeg4";
    case Container::Asf:
        return "Asf";
    }
    return "?";
}

struct TempDir {
    fs::path path;
    TempDir() {
        std::error_code ec;
        path = fs::temp_directory_path(ec) /
               ("keel-system-codecs-test-" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

/// A path as Keel's file functions take it: UTF-8.
[[nodiscard]] std::string utf8(const fs::path& path) {
    return base::utf8FromPath(path);
}

} // namespace

KEEL_TEST(audiofile_sniffs_each_compressed_container_from_its_first_bytes) {
    // What the whole of each is, and what its first 16 bytes alone are: a single frame header, a
    // tag's own header (whose stream is past the 16 and so taken to be MP3), a box's size and type,
    // the GUID. That is the least a caller can hand sniff and still be answered.
    struct Case {
        const char* what;
        Bytes bytes;
        Container whole;
        Container first16;
    };
    std::vector<Case> cases;
    {
        Bytes b;
        putMp3Frames(b, 3);
        cases.push_back({"three MP3 frames", b, Container::Mp3, Container::Mp3});
    }
    {
        Bytes b;
        putId3(b, 100);
        putMp3Frames(b, 2);
        cases.push_back({"an ID3v2.3 tag, then MP3 frames", b, Container::Mp3, Container::Mp3});
    }
    {
        Bytes b;
        putId3(b, 5000, 4);
        b.resize(64);
        cases.push_back({"an ID3v2.4 tag longer than the bytes given", b, Container::Mp3, Container::Mp3});
    }
    {
        Bytes b;
        putAdtsFrames(b, 3);
        cases.push_back({"three ADTS frames", b, Container::Adts, Container::Adts});
    }
    {
        Bytes b;
        putId3(b, 40);
        putAdtsFrames(b, 2);
        cases.push_back({"an ID3v2 tag, then ADTS frames", b, Container::Adts, Container::Mp3});
    }
    {
        Bytes b;
        putId3(b, 40, 2);
        putText(b, "fLaC");
        putZeros(b, 38);
        cases.push_back({"an ID3v2.2 tag, then FLAC", b, Container::Flac, Container::Mp3});
    }
    {
        Bytes b;
        putFtyp(b);
        putZeros(b, 64);
        cases.push_back({"an ftyp box", b, Container::Mpeg4, Container::Mpeg4});
    }
    {
        Bytes b;
        putAsf(b);
        cases.push_back({"the ASF header GUID", b, Container::Asf, Container::Asf});
    }
    for (const Case& c : cases) {
        const Container whole = sniff(span(c.bytes));
        const Container head = sniff(span(c.bytes).first(16));
        std::printf("  %s: %s, first 16 bytes %s\n", c.what, nameOf(whole), nameOf(head));
        KEEL_CHECK(whole == c.whole);
        KEEL_CHECK(head == c.first16);
    }

    // Which of them the operating system decodes.
    KEEL_CHECK(needsSystemCodecs(Container::Mp3));
    KEEL_CHECK(needsSystemCodecs(Container::Adts));
    KEEL_CHECK(needsSystemCodecs(Container::Mpeg4));
    KEEL_CHECK(needsSystemCodecs(Container::Asf));
    KEEL_CHECK_FALSE(needsSystemCodecs(Container::Unknown));
    KEEL_CHECK_FALSE(needsSystemCodecs(Container::Wave));
    KEEL_CHECK_FALSE(needsSystemCodecs(Container::Aiff));
    KEEL_CHECK_FALSE(needsSystemCodecs(Container::Flac));
}

KEEL_TEST(audiofile_sniff_still_answers_unknown_for_garbage) {
    // Near misses of every new magic, each one byte or one rule away from the real thing.
    std::vector<std::pair<const char*, Bytes>> misses;
    {
        Bytes b;
        putMp3Frames(b, 1);
        putZeros(b, 600);
        misses.emplace_back("an MP3 frame header with no second frame where its frame ends", b);
    }
    {
        Bytes b;
        putAdtsFrames(b, 1);
        putZeros(b, 600);
        misses.emplace_back("an ADTS header with no second frame where its frame ends", b);
    }
    {
        Bytes b;
        putMp3Frames(b, 3);
        b[1] = std::byte{0xFD}; // layer II: MPEG audio, but not MP3
        misses.emplace_back("an MPEG-1 layer II frame", b);
    }
    {
        Bytes b;
        putMp3Frames(b, 3);
        b[2] = std::byte{0xF0}; // bitrate index 15, which is forbidden
        misses.emplace_back("an MP3 header with a forbidden bitrate", b);
    }
    {
        Bytes b;
        putId3(b, 40, 5);
        putMp3Frames(b, 1);
        misses.emplace_back("an ID3 tag of version 2.5, which does not exist", b);
    }
    {
        Bytes b;
        putId3(b, 40);
        b[9] = std::byte{0x80}; // a size byte with its top bit set is not syncsafe
        misses.emplace_back("an ID3 tag whose size is not syncsafe", b);
    }
    {
        Bytes b;
        putFtyp(b);
        b[3] = std::byte{12}; // too short to hold a major brand and a minor version
        misses.emplace_back("an ftyp box of 12 bytes", b);
    }
    {
        Bytes b;
        putAsf(b);
        b[15] = std::byte{0x6D};
        misses.emplace_back("the ASF GUID with its last byte wrong", b);
    }
    {
        Bytes b;
        putText(b, "OggS");
        putZeros(b, 60);
        misses.emplace_back("an Ogg page, which Keel does not read", b);
    }
    misses.emplace_back("4096 zeros", Bytes(4096, std::byte{0}));
    misses.emplace_back("4096 bytes of 0xFF", Bytes(4096, std::byte{0xFF}));
    for (const auto& [what, bytes] : misses) {
        const Container got = sniff(span(bytes));
        if (got != Container::Unknown) {
            std::printf("  %s: %s\n", what, nameOf(got));
        }
        KEEL_CHECK(got == Container::Unknown);
    }

    // Random bytes, and random bytes that begin with a valid MP3 or ADTS header: without a second
    // frame that agrees, a sync is not believed.
    Garbage garbage(0x5EEDu);
    int believed = 0;
    for (int i = 0; i < 3000; ++i) {
        Bytes b = garbage.bytes(4096);
        if (i % 3 == 1) {
            Bytes head;
            putMp3Frames(head, 1);
            std::copy(head.begin(), head.begin() + 4, b.begin());
        } else if (i % 3 == 2) {
            Bytes head;
            putAdtsFrames(head, 1);
            std::copy(head.begin(), head.begin() + 7, b.begin());
        }
        if (sniff(span(b)) != Container::Unknown) {
            ++believed;
        }
    }
    std::printf("  3000 buffers of garbage, 2000 of them behind a valid frame header: %d believed\n",
                believed);
    KEEL_CHECK_EQ(believed, 0);
}

KEEL_TEST(audiofile_reads_compressed_containers_only_from_a_file) {
    base::NonRealtime nrt;
    // The in-memory entry points are what the fuzzer calls on arbitrary bytes. They refuse every
    // compressed container before the system decoder is entered, so no fuzzed byte reaches it.
    std::vector<Bytes> heads(5);
    putMp3Frames(heads[0], 4);
    putId3(heads[1], 30);
    putMp3Frames(heads[1], 2);
    putAdtsFrames(heads[2], 4);
    putFtyp(heads[3]);
    putZeros(heads[3], 100);
    putAsf(heads[4]);
    putZeros(heads[4], 100);
    const std::uint64_t entriesBefore = detail::systemEntries();
    for (const Bytes& head : heads) {
        const Container container = sniff(span(head));
        KEEL_CHECK(needsSystemCodecs(container));
        auto decoded = decode(nrt, span(head));
        KEEL_CHECK_FALSE(decoded.ok());
        KEEL_CHECK(decoded.status().error().is(base::BaseError::Unsupported));
        KEEL_CHECK(std::strstr(decoded.status().error().message, "from a file") != nullptr);
        auto inspected = inspect(span(head));
        KEEL_CHECK_FALSE(inspected.ok());
        KEEL_CHECK(inspected.status().error().is(base::BaseError::Unsupported));
    }
    // Every prefix of each, too, which is what a fuzzer's mutations mostly look like.
    for (const Bytes& head : heads) {
        for (std::size_t n = 0; n <= head.size(); ++n) {
            static_cast<void>(decode(nrt, span(head).first(n)).ok());
        }
    }
    const std::uint64_t entries = detail::systemEntries() - entriesBefore;
    std::printf("  entries into the system decoder from memory: %llu\n",
                static_cast<unsigned long long>(entries));
    KEEL_CHECK_EQ(entries, std::uint64_t{0});
}

KEEL_TEST(audiofile_reads_flac_behind_an_id3_tag_of_any_length) {
    base::NonRealtime nrt;
    // Some taggers put an ID3v2 tag in front of a FLAC stream. The vendored decoder steps over it, so
    // it stays FLAC that Keel decodes itself: in memory, and from a file whose tag runs past the
    // 64 KiB the reader first looks at, where the bytes after the tag are read on their own.
    const std::string seed = std::string(KEEL_AUDIOFILE_SEED_DIR) + "/tone.flac";
    auto flac = base::readFile(nrt, seed.c_str());
    KEEL_REQUIRE(flac.ok());
    auto plain = decode(nrt, span(flac.value()));
    KEEL_REQUIRE(plain.ok());
    const std::uint32_t frames = plain.value().frames();
    TempDir dir;
    for (const std::uint32_t body : {32u, 100000u}) {
        Bytes tagged;
        putId3(tagged, body);
        tagged.insert(tagged.end(), flac.value().begin(), flac.value().end());
        const std::string path = utf8(dir.path / ("tagged-" + std::to_string(body) + ".flac"));
        KEEL_REQUIRE(base::writeFile(nrt, path.c_str(), span(tagged)).ok());
        auto inMemory = decode(nrt, span(tagged));
        auto fromFile = decodeFile(nrt, path.c_str());
        std::printf(
            "  behind a %u-byte tag: sniffed %s; in memory %s, from the file %s\n", body + 10,
            nameOf(sniff(span(tagged))), inMemory.ok() ? "decoded" : inMemory.status().error().message,
            fromFile.ok() ? nameOf(fromFile.value().source.container) : fromFile.status().error().message);
        KEEL_CHECK(sniff(span(tagged)) == Container::Flac);
        KEEL_REQUIRE(inMemory.ok() && fromFile.ok());
        for (const Clip* clip : {&inMemory.value(), &fromFile.value()}) {
            KEEL_CHECK(clip->source.container == Container::Flac);
            KEEL_REQUIRE_EQ(clip->frames(), frames);
            KEEL_REQUIRE_EQ(clip->channels(), plain.value().channels());
            for (std::uint32_t c = 0; c < clip->channels(); ++c) {
                KEEL_CHECK(std::memcmp(clip->samples.channelPointers()[c],
                                       plain.value().samples.channelPointers()[c],
                                       sizeof(float) * frames) == 0);
            }
        }
    }
}

#if KEEL_OS_WINDOWS

namespace {

// ---- Writing the files: Media Foundation's own encoders ------------------------------------------

/// Media Foundation's encoding side, loaded at run time as the decoder loads its own.
struct Encoders {
    decltype(&::MFStartup) startup = nullptr;
    decltype(&::MFShutdown) shutdown = nullptr;
    decltype(&::MFCreateAttributes) createAttributes = nullptr;
    decltype(&::MFCreateMediaType) createMediaType = nullptr;
    decltype(&::MFCreateMemoryBuffer) createMemoryBuffer = nullptr;
    decltype(&::MFCreateSample) createSample = nullptr;
    decltype(&::MFCreateSinkWriterFromURL) createSinkWriter = nullptr;
    decltype(&::MFTranscodeGetAudioOutputAvailableTypes) outputTypes = nullptr;
    bool present = false;
};

template <class Function>
bool entry(HMODULE module, const char* name, Function& out) {
    out = module == nullptr ? nullptr : std::bit_cast<Function>(GetProcAddress(module, name));
    return out != nullptr;
}

const Encoders& encoders() {
    static const Encoders loaded = [] {
        Encoders e;
        const HMODULE platform = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        const HMODULE readWrite = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        const HMODULE engine = LoadLibraryExW(L"mf.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        e.present = entry(platform, "MFStartup", e.startup) && entry(platform, "MFShutdown", e.shutdown) &&
                    entry(platform, "MFCreateAttributes", e.createAttributes) &&
                    entry(platform, "MFCreateMediaType", e.createMediaType) &&
                    entry(platform, "MFCreateMemoryBuffer", e.createMemoryBuffer) &&
                    entry(platform, "MFCreateSample", e.createSample) &&
                    entry(readWrite, "MFCreateSinkWriterFromURL", e.createSinkWriter) &&
                    entry(engine, "MFTranscodeGetAudioOutputAvailableTypes", e.outputTypes);
        return e;
    }();
    return loaded;
}

template <class T>
class Ref {
public:
    Ref() noexcept = default;
    ~Ref() { reset(); }
    Ref(const Ref&) = delete;
    Ref& operator=(const Ref&) = delete;
    Ref(Ref&& other) noexcept : p_(std::exchange(other.p_, nullptr)) {}
    Ref& operator=(Ref&& other) noexcept {
        if (this != &other) {
            reset();
            p_ = std::exchange(other.p_, nullptr);
        }
        return *this;
    }
    void reset() noexcept {
        if (p_ != nullptr) {
            p_->Release();
            p_ = nullptr;
        }
    }
    [[nodiscard]] T* get() const noexcept { return p_; }
    [[nodiscard]] T* operator->() const noexcept { return p_; }
    [[nodiscard]] T** put() noexcept {
        reset();
        return &p_;
    }

private:
    T* p_ = nullptr;
};

/// COM and Media Foundation on the test's own thread while it writes a file, ended again after.
struct EncoderSession {
    bool com = false;
    bool started = false;
    EncoderSession() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        com = hr == S_OK || hr == S_FALSE;
        started = SUCCEEDED(encoders().startup(MF_VERSION, MFSTARTUP_LITE));
    }
    ~EncoderSession() {
        if (started) {
            encoders().shutdown();
        }
        if (com) {
            CoUninitialize();
        }
    }
    EncoderSession(const EncoderSession&) = delete;
    EncoderSession& operator=(const EncoderSession&) = delete;
};

// The tone every file carries: two seconds at 44.1 kHz, 440 Hz at half scale on the left and 660 Hz
// at a quarter on the right, so that swapped channels differ in pitch and in level.
constexpr std::uint32_t kRate = 44100;
constexpr std::uint32_t kToneFrames = 2 * kRate;
constexpr double kTwoPi = 6.283185307179586;
constexpr double kHz[2] = {440.0, 660.0};
constexpr double kPeak[2] = {0.5, 0.25};

[[nodiscard]] double tone(std::uint32_t channel, std::uint32_t frame) {
    return kPeak[channel] * std::sin(kTwoPi * kHz[channel] * static_cast<double>(frame) / kRate);
}

struct Codec {
    const char* name;
    const GUID* container; ///< MFTranscodeContainerType_*
    const GUID* subtype;   ///< MFAudioFormat_*
    Container sniffed;
    const wchar_t* extension;
};

[[nodiscard]] Codec aacInMpeg4() {
    return {"AAC in MPEG-4", &MFTranscodeContainerType_MPEG4, &MFAudioFormat_AAC, Container::Mpeg4, L".m4a"};
}
[[nodiscard]] Codec aacInAdts() {
    return {"AAC in ADTS", &MFTranscodeContainerType_ADTS, &MFAudioFormat_AAC, Container::Adts, L".aac"};
}
[[nodiscard]] Codec wma() {
    return {"WMA", &MFTranscodeContainerType_ASF, &MFAudioFormat_WMAudioV8, Container::Asf, L".wma"};
}
[[nodiscard]] Codec mp3() {
    return {"MP3", &MFTranscodeContainerType_MP3, &MFAudioFormat_MP3, Container::Mp3, L".mp3"};
}

enum class Wrote { Yes, NoEncoder, Failed };

/// Writes the tone to `path` with the codec's encoder, at the highest bitrate it offers at or below
/// 128 kbit/s for 44.1 kHz stereo. NoEncoder when this Windows lists no such output for it.
[[nodiscard]] Wrote writeTone(const fs::path& path, const Codec& codec) {
    const Encoders& mf = encoders();
    if (!mf.present) {
        return Wrote::NoEncoder;
    }
    EncoderSession session;
    if (!session.started) {
        return Wrote::Failed;
    }
    Ref<IMFCollection> types;
    if (FAILED(mf.outputTypes(*codec.subtype, MFT_ENUM_FLAG_ALL, nullptr, types.put()))) {
        return Wrote::NoEncoder;
    }
    DWORD count = 0;
    if (FAILED(types->GetElementCount(&count))) {
        return Wrote::Failed;
    }
    Ref<IMFMediaType> chosen;
    UINT32 chosenBytes = 0;
    for (DWORD i = 0; i < count; ++i) {
        Ref<IUnknown> element;
        Ref<IMFMediaType> type;
        if (FAILED(types->GetElement(i, element.put())) ||
            FAILED(element->QueryInterface(IID_PPV_ARGS(type.put())))) {
            continue;
        }
        UINT32 rate = 0;
        UINT32 channels = 0;
        UINT32 bytes = 0;
        static_cast<void>(type->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate));
        static_cast<void>(type->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels));
        static_cast<void>(type->GetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &bytes));
        if (rate == kRate && channels == 2 && bytes <= 16000 && bytes > chosenBytes) {
            chosen = std::move(type);
            chosenBytes = bytes;
        }
    }
    if (chosen.get() == nullptr) {
        return Wrote::NoEncoder;
    }

    Ref<IMFAttributes> attributes;
    Ref<IMFSinkWriter> writer;
    DWORD stream = 0;
    if (FAILED(mf.createAttributes(attributes.put(), 2)) ||
        FAILED(attributes->SetGUID(MF_TRANSCODE_CONTAINERTYPE, *codec.container)) ||
        FAILED(attributes->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE)) ||
        FAILED(mf.createSinkWriter(path.c_str(), nullptr, attributes.get(), writer.put())) ||
        FAILED(writer->AddStream(chosen.get(), &stream))) {
        return Wrote::Failed;
    }
    Ref<IMFMediaType> input;
    if (FAILED(mf.createMediaType(input.put())) ||
        FAILED(input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)) ||
        FAILED(input->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM)) ||
        FAILED(input->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16)) ||
        FAILED(input->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate)) ||
        FAILED(input->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2)) ||
        FAILED(input->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4)) ||
        FAILED(input->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 4 * kRate)) ||
        FAILED(writer->SetInputMediaType(stream, input.get(), nullptr)) || FAILED(writer->BeginWriting())) {
        return Wrote::Failed;
    }
    constexpr std::uint32_t kChunk = kRate / 10;
    for (std::uint32_t at = 0; at < kToneFrames; at += kChunk) {
        const std::uint32_t frames = std::min(kChunk, kToneFrames - at);
        Ref<IMFMediaBuffer> buffer;
        Ref<IMFSample> sample;
        BYTE* data = nullptr;
        if (FAILED(mf.createMemoryBuffer(frames * 4, buffer.put())) ||
            FAILED(buffer->Lock(&data, nullptr, nullptr))) {
            return Wrote::Failed;
        }
        for (std::uint32_t f = 0; f < frames; ++f) {
            for (std::uint32_t c = 0; c < 2; ++c) {
                const auto value = static_cast<std::int16_t>(std::lround(tone(c, at + f) * 32767.0));
                std::memcpy(data + (static_cast<std::size_t>(f) * 2 + c) * 2, &value, 2);
            }
        }
        static_cast<void>(buffer->Unlock());
        if (FAILED(buffer->SetCurrentLength(frames * 4)) || FAILED(mf.createSample(sample.put())) ||
            FAILED(sample->AddBuffer(buffer.get())) ||
            FAILED(sample->SetSampleTime(static_cast<LONGLONG>(at) * 10000000 / kRate)) ||
            FAILED(sample->SetSampleDuration(static_cast<LONGLONG>(frames) * 10000000 / kRate)) ||
            FAILED(writer->WriteSample(stream, sample.get()))) {
            return Wrote::Failed;
        }
    }
    return SUCCEEDED(writer->Finalize()) ? Wrote::Yes : Wrote::Failed;
}

/// Writes a codec's tone into `dir` under `stem` plus the codec's extension; the path, or empty with
/// the reason printed. `skipped` says the encoder is not on this machine.
[[nodiscard]] fs::path writeToneInto(const fs::path& dir, const wchar_t* stem, const Codec& codec,
                                     bool& skipped) {
    const fs::path path = dir / (std::wstring(stem) + codec.extension);
    skipped = false;
    switch (writeTone(path, codec)) {
    case Wrote::Yes:
        return path;
    case Wrote::NoEncoder:
        std::printf("  this Windows has no %s encoder\n", codec.name);
        skipped = true;
        return {};
    case Wrote::Failed:
        std::printf("  the %s encoder failed\n", codec.name);
        return {};
    }
    return {};
}

// ---- Measuring what came back ---------------------------------------------------------------------

/// The power of one frequency in a channel through a Hann window: one bin of a DFT, at any frequency.
[[nodiscard]] double powerAt(const float* x, std::uint32_t frames, double hz) {
    double re = 0.0;
    double im = 0.0;
    const double step = kTwoPi * hz / kRate;
    for (std::uint32_t n = 0; n < frames; ++n) {
        const double window = 0.5 - 0.5 * std::cos(kTwoPi * n / (frames - 1));
        const double v = static_cast<double>(x[n]) * window;
        re += v * std::cos(step * n);
        im -= v * std::sin(step * n);
    }
    return re * re + im * im;
}

[[nodiscard]] double decibels(double ratio) {
    return 10.0 * std::log10(ratio);
}

/// A channel's RMS over the tone's own length: a codec's priming and padding add only silence, so a
/// decode that kept the tone's energy has the tone's RMS by this measure, wherever the tone sits.
[[nodiscard]] double rmsOverTone(const float* x, std::uint32_t frames) {
    double sum = 0.0;
    for (std::uint32_t n = 0; n < frames; ++n) {
        sum += static_cast<double>(x[n]) * static_cast<double>(x[n]);
    }
    return std::sqrt(sum / kToneFrames);
}

/// The first bytes of a file, as a product's drop test reads them.
[[nodiscard]] Bytes headOf(const fs::path& path, std::size_t count) {
    base::NonRealtime nrt;
    auto bytes = base::readFile(nrt, utf8(path).c_str());
    if (!bytes.ok()) {
        return {};
    }
    Bytes head = std::move(bytes.value());
    head.resize(std::min(head.size(), count));
    return head;
}

/// A file's first `count` bytes written to `to`: the file as a download that stopped would leave it.
[[nodiscard]] bool writeCut(const fs::path& from, const fs::path& to, std::size_t count) {
    base::NonRealtime nrt;
    const Bytes head = headOf(from, count);
    return base::writeFile(nrt, utf8(to).c_str(), span(head)).ok();
}

/// The frames a codec may add to the tone: priming at the start and padding to a whole frame at the
/// end, which is a frame or two of the codec's (MP3 frames are 1152 samples, AAC's 1024, WMA's 2048
/// at this rate). A tenth of a second holds more than any of them adds; the measured excess prints.
constexpr std::uint32_t kPaddingAllowed = kRate / 10;

/// Writes the codec's tone, then reads it back through audiofile the way a product would: sniffed
/// from its first bytes, inspected, decoded, and measured against the tone that went in.
void checkRoundTrip(keel::testing::Context& ctx, const Codec& codec) {
    if (!encoders().present) {
        KEEL_SKIP("this Windows has no Media Foundation to write the file with");
    }
    TempDir dir;
    bool skipped = false;
    const fs::path file = writeToneInto(dir.path, L"tone", codec, skipped);
    if (skipped && codec.sniffed == Container::Mp3) {
        KEEL_SKIP("this Windows has no MP3 encoder, so the MP3 case is skipped rather than failed");
    }
    KEEL_REQUIRE(!file.empty());
    base::NonRealtime nrt;
    const std::string path = utf8(file);

    const Bytes head = headOf(file, 4096);
    KEEL_CHECK(sniff(span(head)) == codec.sniffed);
    KEEL_CHECK(sniff(span(head).first(16)) == codec.sniffed);

    auto info = inspectFile(nrt, path.c_str());
    if (!info.ok()) {
        std::printf("  %s, inspectFile: %s\n", codec.name, info.status().error().message);
    }
    KEEL_REQUIRE(info.ok());
    KEEL_CHECK(info.value().container == codec.sniffed);
    KEEL_CHECK(info.value().sampleType == SampleType::Coded);
    KEEL_CHECK(info.value().sampleRate == 44100.0);
    KEEL_CHECK_EQ(info.value().channels, 2u);
    KEEL_CHECK_EQ(info.value().bitsPerSample, std::uint16_t{0});

    auto decoded = decodeFile(nrt, path.c_str());
    if (!decoded.ok()) {
        std::printf("  %s, decodeFile: %s\n", codec.name, decoded.status().error().message);
    }
    KEEL_REQUIRE(decoded.ok());
    const Clip& clip = decoded.value();
    KEEL_CHECK(clip.sampleRate == 44100.0);
    KEEL_REQUIRE_EQ(clip.channels(), 2u);
    KEEL_CHECK(clip.source.container == codec.sniffed);
    KEEL_CHECK(clip.source.sampleType == SampleType::Coded);
    KEEL_CHECK(clip.source.sampleRate == 44100.0);
    KEEL_CHECK_EQ(clip.source.frames, std::uint64_t{clip.frames()});

    // The length: nothing of the tone lost, and no more added than priming and padding account for.
    // The length inspectFile reported is the file's statement (or, for MP3 and ADTS, Media
    // Foundation's estimate from the file's size); it is held to the same tenth of a second.
    const std::uint32_t frames = clip.frames();
    const std::uint64_t stated = info.value().frames;
    std::printf("  %s: %u frames decoded for the %u written (%+d, %.1f ms); %llu stated (%+lld)\n",
                codec.name, frames, kToneFrames, static_cast<int>(frames) - static_cast<int>(kToneFrames),
                1000.0 * (static_cast<double>(frames) - kToneFrames) / kRate,
                static_cast<unsigned long long>(stated),
                static_cast<long long>(stated) - static_cast<long long>(frames));
    KEEL_CHECK(frames >= kToneFrames);
    KEEL_CHECK(frames <= kToneFrames + kPaddingAllowed);
    KEEL_CHECK(stated + kPaddingAllowed >= frames && stated <= frames + std::uint64_t{kPaddingAllowed});

    // Each channel is its own tone: its pitch far above the other channel's, and its level the one
    // written. Swapped channels, interleaved samples read as planar, or a channel lost all fail both.
    const float* const* samples = clip.samples.channelPointers();
    for (std::uint32_t c = 0; c < 2; ++c) {
        const double own = powerAt(samples[c], frames, kHz[c]);
        const double other = powerAt(samples[c], frames, kHz[1 - c]);
        const double apart = decibels(own / std::max(other, 1e-30));
        const double rms = rmsOverTone(samples[c], frames);
        const double expected = kPeak[c] / std::sqrt(2.0);
        const double level = 20.0 * std::log10(std::max(rms, 1e-30) / expected);
        std::printf(
            "  %s, %s: %.0f Hz stands %.1f dB above %.0f Hz; RMS %.5f against %.5f written (%+.3f dB)\n",
            codec.name, c == 0 ? "left" : "right", kHz[c], apart, kHz[1 - c], rms, expected, level);
        KEEL_CHECK(apart >= 40.0);
        KEEL_CHECK(std::fabs(level) <= 0.5);
    }
}

/// Puts a stand-in for Media Foundation's libraries in place for its own lifetime, and restores the
/// real ones however the test leaves.
struct StandIn {
    StandIn(const wchar_t* platform, const wchar_t* reader) noexcept {
        detail::replaceSystemCodecLibraries(platform, reader);
    }
    ~StandIn() { detail::replaceSystemCodecLibraries(nullptr, nullptr); }
    StandIn(const StandIn&) = delete;
    StandIn& operator=(const StandIn&) = delete;
};

} // namespace

KEEL_TEST(audiofile_decodes_aac_in_mpeg4_through_the_system_codecs) {
    checkRoundTrip(ctx, aacInMpeg4());
}

KEEL_TEST(audiofile_decodes_aac_in_adts_through_the_system_codecs) {
    checkRoundTrip(ctx, aacInAdts());
}

KEEL_TEST(audiofile_decodes_wma_through_the_system_codecs) {
    checkRoundTrip(ctx, wma());
}

KEEL_TEST(audiofile_decodes_mp3_through_the_system_codecs) {
    checkRoundTrip(ctx, mp3());
}

KEEL_TEST(audiofile_system_codecs_refuse_a_cut_file_whose_length_is_stated) {
    if (!encoders().present) {
        KEEL_SKIP("this Windows has no Media Foundation to write the file with");
    }
    base::NonRealtime nrt;
    TempDir dir;
    // MPEG-4 and ASF state their length. Media Foundation's MPEG-4 writer puts the box that indexes
    // every frame after the audio, so an MPEG-4 file cut anywhere cannot be opened at all; an ASF file
    // cut short decodes to less than it states, and is refused for that.
    for (const Codec& codec : {aacInMpeg4(), wma()}) {
        bool skipped = false;
        const fs::path file = writeToneInto(dir.path, L"tone", codec, skipped);
        KEEL_REQUIRE(!file.empty());
        const auto size = static_cast<std::size_t>(fs::file_size(file));
        for (const int percent : {5, 25, 50, 75, 90}) {
            const fs::path cut = dir.path / (L"cut" + std::to_wstring(percent) + codec.extension);
            KEEL_REQUIRE(writeCut(file, cut, size * static_cast<std::size_t>(percent) / 100));
            auto decoded = decodeFile(nrt, utf8(cut).c_str());
            std::printf("  %s cut to %d%%: %s\n", codec.name, percent,
                        decoded.ok() ? "decoded" : decoded.status().error().message);
            KEEL_CHECK_FALSE(decoded.ok());
            KEEL_CHECK(!decoded.ok() && decoded.status().error().is(base::BaseError::Corrupt));
        }
    }
    // Every kind cut inside its first 48 bytes still begins like itself, and is refused, not crashed on.
    for (const Codec& codec : {aacInMpeg4(), aacInAdts(), wma(), mp3()}) {
        bool skipped = false;
        const fs::path file = writeToneInto(dir.path, L"whole", codec, skipped);
        if (skipped) {
            continue; // an MP3 encoder this Windows lacks
        }
        KEEL_REQUIRE(!file.empty());
        const fs::path cut = dir.path / (std::wstring(L"head") + codec.extension);
        KEEL_REQUIRE(writeCut(file, cut, 48));
        KEEL_CHECK(sniff(span(headOf(cut, 48))) == codec.sniffed);
        auto decoded = decodeFile(nrt, utf8(cut).c_str());
        std::printf("  %s cut to 48 bytes: %s\n", codec.name,
                    decoded.ok() ? "decoded" : decoded.status().error().message);
        KEEL_CHECK_FALSE(decoded.ok());
    }
}

KEEL_TEST(audiofile_system_codecs_read_a_cut_stream_as_the_shorter_stream_it_is) {
    if (!encoders().present) {
        KEEL_SKIP("this Windows has no Media Foundation to write the file with");
    }
    base::NonRealtime nrt;
    TempDir dir;
    // MP3 and ADTS are streams of frames with no length of their own: Media Foundation estimates one
    // from the file's size. One cut at any point is a shorter stream, and reads as that - never as
    // the length it had before, which nothing in it records.
    for (const Codec& codec : {aacInAdts(), mp3()}) {
        bool skipped = false;
        const fs::path file = writeToneInto(dir.path, L"tone", codec, skipped);
        if (skipped) {
            std::printf("  %s skipped\n", codec.name);
            continue;
        }
        KEEL_REQUIRE(!file.empty());
        auto whole = decodeFile(nrt, utf8(file).c_str());
        KEEL_REQUIRE(whole.ok());
        const std::uint32_t wholeFrames = whole.value().frames();
        const auto size = static_cast<std::size_t>(fs::file_size(file));
        for (const int percent : {5, 25, 50, 75, 90}) {
            const fs::path cut = dir.path / (L"cut" + std::to_wstring(percent) + codec.extension);
            KEEL_REQUIRE(writeCut(file, cut, size * static_cast<std::size_t>(percent) / 100));
            auto decoded = decodeFile(nrt, utf8(cut).c_str());
            auto info = inspectFile(nrt, utf8(cut).c_str());
            if (!decoded.ok() || !info.ok()) {
                std::printf("  %s cut to %d%%: %s\n", codec.name, percent,
                            !decoded.ok() ? decoded.status().error().message : info.status().error().message);
                KEEL_CHECK(false);
                continue;
            }
            const std::uint32_t frames = decoded.value().frames();
            std::printf("  %s cut to %d%%: %u of %u frames, %llu stated\n", codec.name, percent, frames,
                        wholeFrames, static_cast<unsigned long long>(info.value().frames));
            KEEL_CHECK(frames > 0 && frames < wholeFrames);
            KEEL_CHECK_EQ(decoded.value().source.frames, std::uint64_t{frames});
            // What the cut file states is its own length, not the whole's.
            KEEL_CHECK(info.value().frames < wholeFrames);
        }
    }
}

KEEL_TEST(audiofile_system_codecs_check_the_limits_before_and_during_the_decode) {
    if (!encoders().present) {
        KEEL_SKIP("this Windows has no Media Foundation to write the file with");
    }
    base::NonRealtime nrt;
    TempDir dir;
    bool skipped = false;
    const fs::path file = writeToneInto(dir.path, L"tone", aacInMpeg4(), skipped);
    KEEL_REQUIRE(!file.empty());
    const std::string path = utf8(file);
    auto whole = decodeFile(nrt, path.c_str());
    KEEL_REQUIRE(whole.ok());
    const std::uint64_t decodedFrames = whole.value().frames();

    // Refused before anything is allocated: what the file states is already past the limit. Every
    // buffer a decode holds comes from alignedAlloc, whose requests are counted.
    struct UpFront {
        const char* what;
        Limits limits;
        const char* message;
    };
    const UpFront cases[] = {
        {"maxFrames half the length", Limits{.maxFrames = decodedFrames / 2}, "longer than allowed"},
        {"one channel", Limits{.maxChannels = 1}, "more channels than allowed"},
        {"maxSamples below two channels' worth", Limits{.maxSamples = decodedFrames}, "longer than allowed"},
        {"maxFileBytes below the file's size", Limits{.maxFileBytes = 1000}, "larger than allowed"},
    };
    for (const UpFront& c : cases) {
        const std::uint64_t allocationsBefore = base::alignedAllocationCount();
        auto refused = decodeFile(nrt, path.c_str(), c.limits);
        const std::uint64_t allocations = base::alignedAllocationCount() - allocationsBefore;
        std::printf("  %s: %s, %llu buffers allocated\n", c.what,
                    refused.ok() ? "decoded" : refused.status().error().message,
                    static_cast<unsigned long long>(allocations));
        KEEL_CHECK_FALSE(refused.ok());
        KEEL_CHECK(!refused.ok() && refused.status().error().is(base::BaseError::Capacity));
        KEEL_CHECK(!refused.ok() && std::strstr(refused.status().error().message, c.message) != nullptr);
        KEEL_CHECK_EQ(allocations, std::uint64_t{0});
    }

    // Stopped during the decode: a file that states less than it decodes passes the first check with
    // the limit at its stated length, and the audio then runs past it. Every codec here states a
    // little less than it decodes except MP3, whose estimate runs long.
    bool stoppedOne = false;
    for (const Codec& codec : {aacInMpeg4(), aacInAdts(), wma()}) {
        const fs::path other = writeToneInto(dir.path, L"limit", codec, skipped);
        KEEL_REQUIRE(!other.empty());
        auto info = inspectFile(nrt, utf8(other).c_str());
        auto full = decodeFile(nrt, utf8(other).c_str());
        KEEL_REQUIRE(info.ok() && full.ok());
        const std::uint64_t stated = info.value().frames;
        const std::uint64_t frames = full.value().frames();
        if (stated >= frames) {
            std::printf("  %s states %llu and decodes %llu: no room to stop it part-way\n", codec.name,
                        static_cast<unsigned long long>(stated), static_cast<unsigned long long>(frames));
            continue;
        }
        auto stopped = decodeFile(nrt, utf8(other).c_str(), Limits{.maxFrames = stated});
        std::printf("  %s with maxFrames at its stated %llu of %llu decoded: %s\n", codec.name,
                    static_cast<unsigned long long>(stated), static_cast<unsigned long long>(frames),
                    stopped.ok() ? "decoded" : stopped.status().error().message);
        KEEL_CHECK_FALSE(stopped.ok());
        KEEL_CHECK(!stopped.ok() && stopped.status().error().is(base::BaseError::Capacity));
        KEEL_CHECK(!stopped.ok() &&
                   std::strstr(stopped.status().error().message, "ran past the limits") != nullptr);
        // And exactly what it decodes is let through.
        auto exact = decodeFile(nrt, utf8(other).c_str(), Limits{.maxFrames = frames});
        KEEL_CHECK(exact.ok() && exact.value().frames() == frames);
        stoppedOne = true;
    }
    KEEL_CHECK(stoppedOne);
}

KEEL_TEST(audiofile_system_codecs_read_a_path_outside_ascii) {
    if (!encoders().present) {
        KEEL_SKIP("this Windows has no Media Foundation to write the file with");
    }
    base::NonRealtime nrt;
    TempDir dir;
    bool skipped = false;
    // U+97F3, outside every ANSI code page a Western host runs in, so a narrow path cannot name it.
    const fs::path file = writeToneInto(dir.path, L"音 tone", aacInMpeg4(), skipped);
    KEEL_REQUIRE(!file.empty());
    const std::string path = utf8(file);
    KEEL_CHECK(path.find("\xE9\x9F\xB3 tone.m4a") != std::string::npos);
    auto info = inspectFile(nrt, path.c_str());
    auto decoded = decodeFile(nrt, path.c_str());
    if (!decoded.ok()) {
        std::printf("  %s\n", decoded.status().error().message);
    }
    KEEL_CHECK(info.ok() && info.value().container == Container::Mpeg4);
    KEEL_REQUIRE(decoded.ok());
    KEEL_CHECK(decoded.value().frames() >= kToneFrames);
    KEEL_CHECK_EQ(decoded.value().channels(), 2u);
}

KEEL_TEST(audiofile_system_codecs_read_a_file_by_what_it_is_not_what_it_is_called) {
    if (!encoders().present) {
        KEEL_SKIP("this Windows has no Media Foundation to write the file with");
    }
    base::NonRealtime nrt;
    TempDir dir;
    bool skipped = false;
    // Media Foundation picks a reader by the name's extension first; audiofile tells it what the bytes
    // are instead, so a file saved under the wrong name, or none, still reads as what it is.
    struct Renamed {
        Codec codec;
        const wchar_t* name;
    };
    for (const Renamed& r : {Renamed{aacInMpeg4(), L"tone.wav"}, Renamed{aacInMpeg4(), L"tone"},
                             Renamed{wma(), L"tone.mp3"}, Renamed{aacInAdts(), L"tone.m4a"}}) {
        const fs::path file = writeToneInto(dir.path, L"original", r.codec, skipped);
        KEEL_REQUIRE(!file.empty());
        const fs::path renamed = dir.path / r.name;
        std::error_code ec;
        fs::copy_file(file, renamed, fs::copy_options::overwrite_existing, ec);
        KEEL_REQUIRE(!ec);
        auto original = decodeFile(nrt, utf8(file).c_str());
        auto decoded = decodeFile(nrt, utf8(renamed).c_str());
        std::printf("  %s named %ls: %s\n", r.codec.name, r.name,
                    decoded.ok() ? "decoded" : decoded.status().error().message);
        KEEL_REQUIRE(original.ok() && decoded.ok());
        KEEL_CHECK(decoded.value().source.container == r.codec.sniffed);
        KEEL_CHECK_EQ(decoded.value().frames(), original.value().frames());
    }
}

KEEL_TEST(audiofile_system_codecs_read_behind_an_id3_tag) {
    if (!encoders().present) {
        KEEL_SKIP("this Windows has no Media Foundation to write the file with");
    }
    base::NonRealtime nrt;
    TempDir dir;
    bool skipped = false;
    // A stream with a tag in front, the tag `body` bytes long plus its header: the stream's own
    // decode is what the tagged file must give, under the kind the stream is.
    const auto behindTag = [&](const Codec& codec, std::uint32_t body) -> base::Result<Clip> {
        const fs::path plain = writeToneInto(dir.path, L"plain", codec, skipped);
        if (plain.empty()) {
            return base::baseError(base::BaseError::Unsupported, "not written");
        }
        const Bytes whole = headOf(plain, std::size_t{1} << 30);
        // Media Foundation's MP3 writer puts a short tag of its own in front; it is replaced.
        const auto own = static_cast<std::size_t>(detail::id3TagBytes(span(whole)));
        Bytes tagged;
        putId3(tagged, body);
        tagged.insert(tagged.end(), whole.begin() + static_cast<std::ptrdiff_t>(own), whole.end());
        const fs::path file = dir.path / (L"tagged" + std::to_wstring(body) + codec.extension);
        if (!base::writeFile(nrt, utf8(file).c_str(), span(tagged)).ok()) {
            return base::baseError(base::BaseError::Io, "not written");
        }
        KEEL_CHECK(sniff(span(tagged)) == codec.sniffed);
        return decodeFile(nrt, utf8(file).c_str());
    };

    // An MP3 whose tag carries a picture runs far past the 64 KiB audiofile first reads; the bytes
    // after the tag decide the kind, and Media Foundation's MP3 reader steps over a tag of any length
    // (300 KB was tried when this was written).
    const Codec mpeg = mp3();
    const fs::path mp3File = writeToneInto(dir.path, L"reference", mpeg, skipped);
    if (!skipped) {
        KEEL_REQUIRE(!mp3File.empty());
        auto reference = decodeFile(nrt, utf8(mp3File).c_str());
        auto tagged = behindTag(mpeg, 100000);
        std::printf("  MP3 behind a 100010-byte tag: %s\n",
                    tagged.ok() ? nameOf(tagged.value().source.container) : tagged.status().error().message);
        KEEL_REQUIRE(reference.ok() && tagged.ok());
        KEEL_CHECK(tagged.value().source.container == Container::Mp3);
        KEEL_CHECK_EQ(tagged.value().frames(), reference.value().frames());
    }

    // AAC in ADTS behind a tag stays ADTS, not the MP3 a tag usually fronts. Media Foundation's ADTS
    // reader finds the stream only behind a short tag: when this was written it read one behind 2,010
    // bytes and none behind 4,010, and a file it cannot read is refused as Corrupt, never read as
    // something else. The long case accepts either, so that a Windows that reads more passes too.
    auto reference =
        decodeFile(nrt, utf8(writeToneInto(dir.path, L"reference", aacInAdts(), skipped)).c_str());
    KEEL_REQUIRE(reference.ok());
    auto shortTag = behindTag(aacInAdts(), 1000);
    auto longTag = behindTag(aacInAdts(), 100000);
    std::printf("  ADTS behind a 1010-byte tag: %s; behind a 100010-byte tag: %s\n",
                shortTag.ok() ? nameOf(shortTag.value().source.container) : shortTag.status().error().message,
                longTag.ok() ? nameOf(longTag.value().source.container) : longTag.status().error().message);
    KEEL_REQUIRE(shortTag.ok());
    KEEL_CHECK(shortTag.value().source.container == Container::Adts);
    KEEL_CHECK_EQ(shortTag.value().frames(), reference.value().frames());
    if (longTag.ok()) {
        KEEL_CHECK(longTag.value().source.container == Container::Adts);
        KEEL_CHECK_EQ(longTag.value().frames(), reference.value().frames());
    } else {
        KEEL_CHECK(longTag.status().error().is(base::BaseError::Corrupt));
    }
}

KEEL_TEST(audiofile_system_codecs_leave_the_callers_apartment_as_they_found_it) {
    if (!encoders().present) {
        KEEL_SKIP("this Windows has no Media Foundation to write the file with");
    }
    TempDir dir;
    bool skipped = false;
    const fs::path file = writeToneInto(dir.path, L"tone", aacInMpeg4(), skipped);
    KEEL_REQUIRE(!file.empty());
    const std::string path = utf8(file);
    // Each case on a thread of its own, as a host's threads are its own. "Afterwards" is what
    // CoInitializeEx answers once the call has returned and the thread's own count is ended: S_OK
    // means the thread holds no apartment, so the call left none started behind it.
    struct Probe {
        bool decoded = false;
        bool codecs = false;
        HRESULT afterwards = E_FAIL;
    };

    Probe bare;
    std::thread([&] {
        base::NonRealtime nrt;
        bare.decoded = decodeFile(nrt, path.c_str()).ok();
        bare.codecs = checkSystemCodecs(nrt).ok();
        bare.afterwards = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (SUCCEEDED(bare.afterwards)) {
            CoUninitialize();
        }
    }).join();
    std::printf("  a thread with no apartment: decoded %d, afterwards 0x%08lx\n", bare.decoded,
                static_cast<unsigned long>(bare.afterwards));
    KEEL_CHECK(bare.decoded);
    KEEL_CHECK(bare.codecs);
    KEEL_CHECK(bare.afterwards == S_OK);

    // A host's UI thread is single-threaded: the call answers RPC_E_CHANGED_MODE inside, decodes
    // there, and leaves the apartment the host made. S_FALSE afterwards is "already that apartment".
    Probe single;
    HRESULT singleStarted = E_FAIL;
    std::thread([&] {
        base::NonRealtime nrt;
        singleStarted = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        single.decoded = decodeFile(nrt, path.c_str()).ok();
        single.codecs = checkSystemCodecs(nrt).ok();
        single.afterwards = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (SUCCEEDED(single.afterwards)) {
            CoUninitialize();
        }
        if (SUCCEEDED(singleStarted)) {
            CoUninitialize();
        }
    }).join();
    std::printf("  a single-threaded apartment: decoded %d, afterwards 0x%08lx\n", single.decoded,
                static_cast<unsigned long>(single.afterwards));
    KEEL_CHECK(singleStarted == S_OK);
    KEEL_CHECK(single.decoded);
    KEEL_CHECK(single.codecs);
    KEEL_CHECK(single.afterwards == S_FALSE);

    // A thread already in the multithreaded apartment: the call counts once more in it and once less
    // on its way out, so the thread's own CoUninitialize is the last one.
    Probe multi;
    std::thread([&] {
        base::NonRealtime nrt;
        const HRESULT started = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        multi.decoded = decodeFile(nrt, path.c_str()).ok();
        multi.codecs = checkSystemCodecs(nrt).ok();
        if (SUCCEEDED(started)) {
            CoUninitialize();
        }
        multi.afterwards = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (SUCCEEDED(multi.afterwards)) {
            CoUninitialize();
        }
    }).join();
    std::printf("  the multithreaded apartment: decoded %d, afterwards 0x%08lx\n", multi.decoded,
                static_cast<unsigned long>(multi.afterwards));
    KEEL_CHECK(multi.decoded);
    KEEL_CHECK(multi.codecs);
    KEEL_CHECK(multi.afterwards == S_OK);
}

KEEL_TEST(audiofile_system_codecs_say_why_when_this_windows_has_none) {
    base::NonRealtime nrt;
    TempDir dir;
    // Any file that begins like a compressed container will do: a missing Media Foundation is found
    // before the file is opened. This one only begins like MPEG-4.
    Bytes bytes;
    putFtyp(bytes);
    putZeros(bytes, 1000);
    const std::string path = utf8(dir.path / L"stand-in.m4a");
    KEEL_REQUIRE(base::writeFile(nrt, path.c_str(), span(bytes)).ok());
    {
        // A Windows "N" edition without the Media Feature Pack has neither library.
        const StandIn absent(L"keel-absent-mfplat.dll", L"keel-absent-mfreadwrite.dll");
        const base::Status codecs = checkSystemCodecs(nrt);
        auto decoded = decodeFile(nrt, path.c_str());
        auto inspected = inspectFile(nrt, path.c_str());
        std::printf("  without the libraries: %s\n", codecs.ok() ? "available" : codecs.error().message);
        KEEL_CHECK(!codecs.ok() && codecs.error().is(base::BaseError::Unsupported));
        KEEL_CHECK(!codecs.ok() && std::strstr(codecs.error().message, "Media Feature Pack") != nullptr);
        KEEL_CHECK(!decoded.ok() && decoded.status().error().message == codecs.error().message);
        KEEL_CHECK(!inspected.ok() && inspected.status().error().message == codecs.error().message);
    }
    {
        // Libraries by those names that lack the entry points: found, and still refused.
        const StandIn incomplete(L"kernel32.dll", L"kernel32.dll");
        const base::Status codecs = checkSystemCodecs(nrt);
        auto decoded = decodeFile(nrt, path.c_str());
        std::printf("  with libraries that lack the functions: %s\n",
                    codecs.ok() ? "available" : codecs.error().message);
        KEEL_CHECK(!codecs.ok() && codecs.error().is(base::BaseError::Unsupported));
        KEEL_CHECK(!codecs.ok() && std::strstr(codecs.error().message, "lacks") != nullptr);
        KEEL_CHECK(!decoded.ok() && decoded.status().error().message == codecs.error().message);
    }
    // The real ones again. On a Windows with Media Foundation the file now reaches the decoder, which
    // refuses a file that only begins like MPEG-4; on one without, the refusal is the real absence.
    const base::Status codecs = checkSystemCodecs(nrt);
    auto decoded = decodeFile(nrt, path.c_str());
    std::printf("  restored: %s; the stand-in file: %s\n", codecs.ok() ? "available" : codecs.error().message,
                decoded.ok() ? "decoded" : decoded.status().error().message);
    KEEL_CHECK_FALSE(decoded.ok());
    if (encoders().present) {
        KEEL_CHECK(codecs.ok());
        KEEL_CHECK(!decoded.ok() && decoded.status().error().is(base::BaseError::Corrupt));
    } else {
        KEEL_CHECK(!codecs.ok() && std::strstr(codecs.error().message, "Media Feature Pack") != nullptr);
    }
}

#endif // KEEL_OS_WINDOWS
