// Compressed audio through Media Foundation (docs/AUDIO_FILES.md, "Compressed audio through the
// operating system"): MP3, AAC in ADTS or MPEG-4, and WMA, decoded by the codecs Windows ships, so Keel
// carries no codec of its own for them and their licences come with the operating system.
//
// Media Foundation is loaded when it is first asked for, never linked. A Windows "N" edition has
// none until the Media Feature Pack is installed, and a plug-in linked against mfplat.lib would not
// load there at all; loaded at run time, its absence is an Unsupported error that says why. The
// libraries stay loaded once found: they are the operating system's, a host has usually loaded them
// already, and unloading one whose work-queue threads may still be winding down is not a risk worth
// a few pages of address space.
//
// Threads: the caller's, which a host owns. Every call joins the thread's COM apartment, or starts
// a multithreaded one and ends it again. A thread the host already made single-threaded answers
// RPC_E_CHANGED_MODE; Media Foundation's objects work from there too, so the call proceeds and
// leaves that apartment alone. MFStartup and MFShutdown are paired within every call, and nothing
// is left started on the thread when it returns.

#include "../containers.hpp"

#include <keel/base/path.hpp>
#include <keel/base/rt_guard.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <utility>
#include <vector>

#include <windows.h>
#include <objbase.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propidl.h>

namespace keel::audiofile {

namespace {

using detail::Coding;
using detail::Layout;

[[nodiscard]] base::Error unsupported(const char* message) noexcept {
    return base::baseError(base::BaseError::Unsupported, message);
}
[[nodiscard]] base::Error corrupt(const char* message) noexcept {
    return base::baseError(base::BaseError::Corrupt, message);
}
[[nodiscard]] base::Error capacity(const char* message) noexcept {
    return base::baseError(base::BaseError::Capacity, message);
}
[[nodiscard]] base::Error systemError(const char* message) noexcept {
    return base::baseError(base::BaseError::SystemCall, message);
}

constexpr const char* kNoMediaFoundation = "this Windows has no Media Foundation (an N edition without the "
                                           "Media Feature Pack), so it cannot read MP3, AAC or WMA";
constexpr const char* kIncomplete = "this Windows's Media Foundation lacks a function Keel needs, so it "
                                    "cannot read MP3, AAC or WMA";

// Media Foundation's GUIDs, spelled out from mfapi.h and mfidl.h so that no GUID library is linked
// and nothing here needs initialising. The audio subtypes are WAVE format tags in the base GUID.
constexpr GUID kMajorType = {0x48eba18e, 0xf8c9, 0x4687, {0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f}};
constexpr GUID kSubtype = {0xf7e34c9a, 0x42e8, 0x4714, {0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5}};
constexpr GUID kChannels = {0x37e48bf5, 0x645e, 0x4c5b, {0x89, 0xde, 0xad, 0xa9, 0xe2, 0x9b, 0x69, 0x6a}};
constexpr GUID kRate = {0x5faeeae7, 0x0290, 0x4c31, {0x9e, 0x8a, 0xc5, 0x34, 0xf6, 0x8d, 0x9d, 0xba}};
constexpr GUID kBits = {0xf2deb57f, 0x40fa, 0x4764, {0xaa, 0x33, 0xed, 0x4f, 0x2d, 0x1f, 0xf6, 0x69}};
constexpr GUID kBlockAlign = {0x322de230, 0x9eeb, 0x43bd, {0xab, 0x7a, 0xff, 0x41, 0x22, 0x51, 0x54, 0x1d}};
constexpr GUID kDuration = {0x6c990d33, 0xbb8e, 0x477a, {0x85, 0x98, 0x0d, 0x5d, 0x96, 0xfc, 0xd8, 0x8a}};
constexpr GUID kAudio = {0x73647561, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
constexpr GUID kFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
constexpr GUID kPcm = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

constexpr DWORD kAllStreams = static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS);
constexpr DWORD kFirstAudio = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
constexpr DWORD kMediaSource = static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE);

/// Media Foundation's entry points, found at run time. The types come from the SDK's declarations,
/// so a signature cannot drift from the one the DLL exports; nothing here links against them.
struct MediaFoundation {
    decltype(&::MFStartup) startup = nullptr;
    decltype(&::MFShutdown) shutdown = nullptr;
    decltype(&::MFCreateFile) createFile = nullptr;
    decltype(&::MFCreateSourceResolver) createResolver = nullptr;
    decltype(&::MFCreateMediaType) createMediaType = nullptr;
    decltype(&::MFCreateSourceReaderFromMediaSource) createReader = nullptr;
    const char* missing = nullptr; ///< why they are not all here; null when they are
};

/// Finds one entry point by its exported name; false when the library has none by that name.
template <class Function>
[[nodiscard]] bool entry(HMODULE module, const char* name, Function& out) noexcept {
    out = std::bit_cast<Function>(GetProcAddress(module, name));
    return out != nullptr;
}

/// Loads the two libraries by name, from System32 only: a plug-in runs in a host's process, and the
/// host's own folder is no place to find the operating system in.
[[nodiscard]] MediaFoundation load(const wchar_t* platformName, const wchar_t* readerName) noexcept {
    MediaFoundation mf;
    const HMODULE platform = LoadLibraryExW(platformName, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const HMODULE reader =
        platform == nullptr ? nullptr : LoadLibraryExW(readerName, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (platform == nullptr || reader == nullptr) {
        mf.missing = kNoMediaFoundation;
        return mf;
    }
    const bool complete = entry(platform, "MFStartup", mf.startup) &&
                          entry(platform, "MFShutdown", mf.shutdown) &&
                          entry(platform, "MFCreateFile", mf.createFile) &&
                          entry(platform, "MFCreateSourceResolver", mf.createResolver) &&
                          entry(platform, "MFCreateMediaType", mf.createMediaType) &&
                          entry(reader, "MFCreateSourceReaderFromMediaSource", mf.createReader);
    if (!complete) {
        mf = MediaFoundation{};
        mf.missing = kIncomplete;
    }
    return mf;
}

MediaFoundation gStandInTable{};
std::atomic<const MediaFoundation*> gStandIn{nullptr};

/// The entry points: loaded once, on the first call that wants them, and kept; or a test's stand-in.
[[nodiscard]] const MediaFoundation& mediaFoundation() noexcept {
    if (const MediaFoundation* standIn = gStandIn.load(std::memory_order_acquire)) {
        return *standIn;
    }
    static const MediaFoundation loaded = load(L"mfplat.dll", L"mfreadwrite.dll");
    return loaded;
}

/// An interface pointer released however the function holding it leaves.
template <class T>
class Com {
public:
    Com() noexcept = default;
    ~Com() { reset(); }
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    Com(Com&& other) noexcept : p_(std::exchange(other.p_, nullptr)) {}
    Com& operator=(Com&& other) noexcept {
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
    /// Where a creating call writes its pointer; whatever was held is released first.
    [[nodiscard]] T** put() noexcept {
        reset();
        return &p_;
    }

private:
    T* p_ = nullptr;
};

/// COM and Media Foundation for the length of one call. Declared before any Media Foundation
/// object in the function that owns it, so every object is released before MFShutdown runs.
class Session {
public:
    explicit Session(const MediaFoundation& mf) noexcept : mf_(mf) {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        // S_FALSE: the thread was already in the multithreaded apartment, and this call counts once
        // more in it. RPC_E_CHANGED_MODE: it is in another apartment, which is not this call's to end.
        ownsCom_ = com == S_OK || com == S_FALSE;
        if (FAILED(com) && com != RPC_E_CHANGED_MODE) {
            status_ = systemError("COM would not start on this thread");
            return;
        }
        if (FAILED(mf_.startup(MF_VERSION, MFSTARTUP_LITE))) { // LITE: no sockets, which files never need
            status_ = unsupported("Media Foundation would not start");
            return;
        }
        started_ = true;
    }
    ~Session() {
        if (started_) {
            mf_.shutdown();
        }
        if (ownsCom_) {
            CoUninitialize();
        }
    }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    [[nodiscard]] base::Status status() const noexcept { return status_; }

private:
    const MediaFoundation& mf_;
    base::Status status_;
    bool ownsCom_ = false;
    bool started_ = false;
};

/// What the decoder delivers, as the source reader agreed to deliver it, and the length the file
/// states in units of 100 ns (zero when it states none).
struct Output {
    std::uint32_t channels = 0;
    std::uint32_t rate = 0;
    Coding coding = Coding::Float32;
    std::uint32_t bytesPerSample = 0;
    std::uint64_t stated = 0;

    [[nodiscard]] bool sameShape(const Output& other) const noexcept {
        return channels == other.channels && rate == other.rate && coding == other.coding &&
               bytesPerSample == other.bytesPerSample;
    }
};

/// Frames in `stated` units of 100 ns at `rate`, to the nearest. A length past anything a file holds
/// saturates rather than wraps, and the limits then refuse it.
[[nodiscard]] std::uint64_t framesIn(std::uint64_t stated, std::uint32_t rate) noexcept {
    const double frames = std::round(static_cast<double>(stated) * static_cast<double>(rate) / 1.0e7);
    return frames >= std::ldexp(1.0, 63) ? std::numeric_limits<std::uint64_t>::max()
                                         : static_cast<std::uint64_t>(frames);
}

/// The first audio stream's current output type, checked for a shape Keel converts.
[[nodiscard]] base::Result<Output> currentOutput(IMFSourceReader& reader) {
    Com<IMFMediaType> type;
    if (FAILED(reader.GetCurrentMediaType(kFirstAudio, type.put()))) {
        return systemError("the source reader has no output type");
    }
    GUID subtype{};
    UINT32 channels = 0;
    UINT32 rate = 0;
    UINT32 bits = 0;
    if (FAILED(type->GetGUID(kSubtype, &subtype)) || FAILED(type->GetUINT32(kChannels, &channels)) ||
        FAILED(type->GetUINT32(kRate, &rate)) || FAILED(type->GetUINT32(kBits, &bits))) {
        return unsupported("the decoder does not say what it delivers");
    }
    Output out;
    out.channels = channels;
    out.rate = rate;
    out.bytesPerSample = bits / 8;
    if (subtype == kFloat && bits == 32) {
        out.coding = Coding::Float32;
    } else if (subtype == kPcm && (bits == 16 || bits == 24 || bits == 32)) {
        out.coding = Coding::PcmSigned;
    } else {
        return unsupported("the decoder delivers samples Keel does not convert");
    }
    if (channels == 0 || rate == 0) {
        return corrupt("compressed audio with no channels or no rate");
    }
    UINT32 align = 0;
    if (SUCCEEDED(type->GetUINT32(kBlockAlign, &align)) && align != channels * out.bytesPerSample) {
        return unsupported("the decoder delivers samples Keel does not convert");
    }
    return out;
}

/// Selects the first audio stream alone and asks its decoder for float, or for integer PCM from a
/// decoder that offers no float; then reads what was agreed and the length the file states.
[[nodiscard]] base::Result<Output> configure(const MediaFoundation& mf, IMFSourceReader& reader) {
    // A video's pictures and a second soundtrack are never decoded.
    if (FAILED(reader.SetStreamSelection(kAllStreams, FALSE)) ||
        FAILED(reader.SetStreamSelection(kFirstAudio, TRUE))) {
        return unsupported("the file holds no audio stream");
    }
    bool agreed = false;
    for (const GUID* subtype : {&kFloat, &kPcm}) {
        Com<IMFMediaType> wanted;
        if (FAILED(mf.createMediaType(wanted.put())) || FAILED(wanted->SetGUID(kMajorType, kAudio)) ||
            FAILED(wanted->SetGUID(kSubtype, *subtype))) {
            return systemError("Media Foundation could not make a media type");
        }
        if (SUCCEEDED(reader.SetCurrentMediaType(kFirstAudio, nullptr, wanted.get()))) {
            agreed = true;
            break;
        }
    }
    if (!agreed) {
        return unsupported("this Windows has no decoder for the file's audio");
    }
    auto out = currentOutput(reader);
    KEEL_TRY(out);
    // MPEG-4 and ASF state their length in their headers; for MP3 and ADTS Media Foundation
    // estimates one, which follows the file's size (a file cut in half states half).
    PROPVARIANT value;
    PropVariantInit(&value);
    if (SUCCEEDED(reader.GetPresentationAttribute(kMediaSource, kDuration, &value)) && value.vt == VT_UI8) {
        out.value().stated = value.uhVal.QuadPart;
    }
    PropVariantClear(&value);
    return out;
}

/// The name the resolver is told the file has. It picks a handler by the name's extension first, so
/// it is told the kind sniff found, whatever the file is really called; it may still try its other
/// handlers when that one refuses.
[[nodiscard]] const wchar_t* nameFor(Container container) noexcept {
    switch (container) {
    case Container::Mp3:
        return L"keel.mp3";
    case Container::Adts:
        return L"keel.aac";
    case Container::Mpeg4:
        return L"keel.m4a";
    case Container::Asf:
        return L"keel.wma";
    default:
        return nullptr;
    }
}

/// A source reader over the file: Media Foundation reads the file itself, from the wide path.
[[nodiscard]] base::Result<Com<IMFSourceReader>> openReader(const MediaFoundation& mf, const char* path,
                                                            Container container) {
    const std::filesystem::path file = base::pathFromUtf8(path);
    Com<IMFByteStream> stream;
    if (FAILED(mf.createFile(MF_ACCESSMODE_READ, MF_OPENMODE_FAIL_IF_NOT_EXIST, MF_FILEFLAGS_NONE,
                             file.c_str(), stream.put()))) {
        return base::baseError(base::BaseError::Io, "Media Foundation could not open the file");
    }
    Com<IMFSourceResolver> resolver;
    if (FAILED(mf.createResolver(resolver.put()))) {
        return systemError("Media Foundation could not make a source resolver");
    }
    const DWORD flags =
        static_cast<DWORD>(MF_RESOLUTION_MEDIASOURCE | MF_RESOLUTION_READ |
                           MF_RESOLUTION_CONTENT_DOES_NOT_HAVE_TO_MATCH_EXTENSION_OR_MIME_TYPE);
    MF_OBJECT_TYPE type = MF_OBJECT_INVALID;
    Com<IUnknown> object;
    Com<IMFMediaSource> source;
    if (FAILED(resolver->CreateObjectFromByteStream(stream.get(), nameFor(container), flags, nullptr, &type,
                                                    object.put())) ||
        type != MF_OBJECT_MEDIASOURCE || FAILED(object->QueryInterface(IID_PPV_ARGS(source.put())))) {
        return corrupt("the operating system cannot read the file as the kind it begins like");
    }
    Com<IMFSourceReader> reader;
    if (FAILED(mf.createReader(source.get(), nullptr, reader.put()))) {
        source->Shutdown(); // no reader took it over, so it is shut down here
        return systemError("Media Foundation could not make a source reader");
    }
    // From here the reader owns the source and shuts it down when it is released.
    return reader;
}

/// The most frames a decode of this shape may produce: the caller's limits and the ceiling.
[[nodiscard]] std::uint64_t frameLimit(const Output& out, const Limits& limits) noexcept {
    return std::min({limits.maxFrames, kFrameCeiling, limits.maxSamples / out.channels});
}

/// The decoder's shape and the length the file states, against the caller's limits, before
/// anything is allocated. A stated length can be wrong, so the decode checks again as it goes.
[[nodiscard]] base::Status checkShape(const Output& out, const Limits& limits) noexcept {
    if (out.channels > limits.maxChannels) {
        return capacity("compressed audio with more channels than allowed");
    }
    if (framesIn(out.stated, out.rate) > frameLimit(out, limits)) {
        return capacity("compressed audio longer than allowed");
    }
    return {};
}

/// Decoded audio gathered while its length is unknown, in blocks: each is one allocation that can be
/// refused (OutOfMemory) rather than end the process, and none is copied again as the audio grows.
constexpr std::uint32_t kBlockFrames = 1u << 16;

struct Gathered {
    std::vector<audio::Buffer<float>> blocks;
    std::uint64_t frames = 0;
};

/// De-interleaves whole frames of `bytes` onto the end of what is gathered.
[[nodiscard]] base::Status append(const base::NonRealtime& nrt, Gathered& gathered, const Output& out,
                                  std::span<const std::byte> bytes) {
    const std::size_t frameBytes = static_cast<std::size_t>(out.bytesPerSample) * out.channels;
    std::uint64_t remaining = bytes.size() / frameBytes;
    std::size_t at = 0;
    while (remaining > 0) {
        if (gathered.frames == static_cast<std::uint64_t>(gathered.blocks.size()) * kBlockFrames) {
            audio::Buffer<float> block(nrt, out.channels, kBlockFrames);
            if (!block.valid()) {
                return base::baseError(base::BaseError::OutOfMemory, "no room for the decoded audio");
            }
            gathered.blocks.push_back(std::move(block));
        }
        const auto offset = static_cast<std::uint32_t>(gathered.frames % kBlockFrames);
        const auto count =
            static_cast<std::uint32_t>(std::min<std::uint64_t>(remaining, kBlockFrames - offset));
        Layout layout;
        layout.samples = bytes.subspan(at, static_cast<std::size_t>(count) * frameBytes);
        layout.coding = out.coding;
        layout.bytesPerSample = out.bytesPerSample;
        layout.littleEndian = true;
        detail::convertSamples(layout, gathered.blocks.back().view().slice(offset, count));
        gathered.frames += count;
        remaining -= count;
        at += static_cast<std::size_t>(count) * frameBytes;
    }
    return {};
}

/// What one read brings: a sample (or none, for a gap), and the flags that say whether the format
/// changed and whether the stream has ended. A read the decoder fails is Corrupt.
struct Read {
    Com<IMFSample> sample;
    DWORD flags = 0;
};

[[nodiscard]] base::Result<Read> readOnce(IMFSourceReader& reader) {
    Read read;
    DWORD stream = 0;
    LONGLONG time = 0;
    if (FAILED(reader.ReadSample(kFirstAudio, 0, &stream, &read.flags, &time, read.sample.put())) ||
        (read.flags & MF_SOURCE_READERF_ERROR) != 0) {
        return corrupt("the operating system's decoder stopped with an error");
    }
    return read;
}

/// MPEG-4 and ASF state their length in their headers, so a decode that ends well short of it was
/// cut off. The margin is wider than these codecs' priming and padding, which are a frame or two of
/// theirs: on this machine's own encoders the decode ran 1 frame past the stated length for AAC in
/// MPEG-4 and 60 past it for WMA. A file cut by less than the margin reads as the shorter file it is.
constexpr std::uint64_t kCutMargin = 8192;

/// How many reads in a row may bring no audio (a gap in the stream, a format settling) before the
/// decoder is taken to be going nowhere.
constexpr std::uint32_t kEmptyReads = 1024;

[[nodiscard]] base::Result<Clip> decodeInSession(const MediaFoundation& mf, const base::NonRealtime& nrt,
                                                 const char* path, Container container,
                                                 const Limits& limits) {
    auto opened = openReader(mf, path, container);
    KEEL_TRY(opened);
    IMFSourceReader& reader = *opened.value().get();
    auto configured = configure(mf, reader);
    KEEL_TRY(configured);
    Output out = configured.value();
    KEEL_TRY(checkShape(out, limits));

    Gathered gathered;
    std::uint32_t empty = 0;
    for (;;) {
        auto read = readOnce(reader);
        KEEL_TRY(read);
        const DWORD flags = read.value().flags;
        if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0) {
            auto changed = currentOutput(reader);
            KEEL_TRY(changed);
            changed.value().stated = out.stated;
            if (gathered.frames == 0) {
                // A decoder may settle its format on the first frame it decodes - HE-AAC doubles its rate
                // once it finds the SBR data - and nothing is kept yet, so the settled one is taken.
                out = changed.value();
                KEEL_TRY(checkShape(out, limits));
            } else if (!changed.value().sameShape(out)) {
                return unsupported("the stream changes its format part-way through");
            }
        }
        if (IMFSample* sample = read.value().sample.get(); sample != nullptr) {
            empty = 0;
            Com<IMFMediaBuffer> buffer;
            BYTE* data = nullptr;
            DWORD length = 0;
            if (FAILED(sample->ConvertToContiguousBuffer(buffer.put())) ||
                FAILED(buffer->Lock(&data, nullptr, &length))) {
                return systemError("the decoder's output could not be read");
            }
            const std::uint64_t frames =
                length / (static_cast<std::uint64_t>(out.bytesPerSample) * out.channels);
            // The limits again, now against what is actually decoded, before any of it is kept.
            const base::Status kept =
                gathered.frames + frames > frameLimit(out, limits)
                    ? base::Status(capacity("the decoded audio ran past the limits"))
                    : append(nrt, gathered, out,
                             std::span<const std::byte>(reinterpret_cast<const std::byte*>(data), length));
            buffer->Unlock();
            KEEL_TRY(kept);
        } else if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) == 0 && ++empty > kEmptyReads) {
            return corrupt("the operating system's decoder keeps answering without audio");
        }
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
            break;
        }
    }
    if (gathered.frames == 0) {
        return corrupt("the file decoded to no audio");
    }
    const bool statesLength = container == Container::Mpeg4 || container == Container::Asf;
    if (statesLength && out.stated > 0 && gathered.frames + kCutMargin < framesIn(out.stated, out.rate)) {
        return corrupt("the file ends before the length it states: it was cut off");
    }

    Clip clip;
    clip.sampleRate = static_cast<double>(out.rate);
    clip.source.container = container;
    clip.source.sampleType = SampleType::Coded;
    clip.source.sampleRate = clip.sampleRate;
    clip.source.channels = out.channels;
    clip.source.frames = gathered.frames;
    // The exact length is known only now: the blocks are copied into a buffer of that length.
    clip.samples = audio::Buffer<float>(nrt, out.channels, static_cast<std::uint32_t>(gathered.frames));
    if (!clip.samples.valid()) {
        return base::baseError(base::BaseError::OutOfMemory, "no room for the decoded audio");
    }
    float* const* destination = clip.samples.channelPointers();
    for (std::size_t b = 0; b < gathered.blocks.size(); ++b) {
        const std::uint64_t first = static_cast<std::uint64_t>(b) * kBlockFrames;
        const auto count =
            static_cast<std::size_t>(std::min<std::uint64_t>(kBlockFrames, gathered.frames - first));
        const float* const* source = gathered.blocks[b].channelPointers();
        for (std::uint32_t c = 0; c < out.channels; ++c) {
            std::memcpy(destination[c] + first, source[c], count * sizeof(float));
        }
    }
    return clip;
}

[[nodiscard]] base::Result<Info> inspectInSession(const MediaFoundation& mf, const char* path,
                                                  Container container) {
    auto opened = openReader(mf, path, container);
    KEEL_TRY(opened);
    IMFSourceReader& reader = *opened.value().get();
    auto configured = configure(mf, reader);
    KEEL_TRY(configured);
    Output out = configured.value();
    // One read, so that a decoder which settles its format on its first frame reports the format a
    // decode delivers.
    auto read = readOnce(reader);
    KEEL_TRY(read);
    if ((read.value().flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0) {
        auto changed = currentOutput(reader);
        KEEL_TRY(changed);
        changed.value().stated = out.stated;
        out = changed.value();
    }
    Info info;
    info.container = container;
    info.sampleType = SampleType::Coded;
    info.sampleRate = static_cast<double>(out.rate);
    info.channels = out.channels;
    info.frames = framesIn(out.stated, out.rate);
    return info;
}

} // namespace

base::Status checkSystemCodecs(const base::NonRealtime& /*nrt*/) {
    const MediaFoundation& mf = mediaFoundation();
    if (mf.missing != nullptr) {
        return unsupported(mf.missing);
    }
    // Found is not yet started: a Media Foundation that will not start reads nothing either.
    const Session session(mf);
    return session.status();
}

namespace detail {

base::Result<Info> inspectWithSystem(const base::NonRealtime& /*nrt*/, const char* path,
                                     Container container) {
    base::guard::check(base::guard::Violation::FileIo);
    countSystemEntry();
    const MediaFoundation& mf = mediaFoundation();
    if (mf.missing != nullptr) {
        return unsupported(mf.missing);
    }
    const Session session(mf);
    KEEL_TRY(session.status());
    return inspectInSession(mf, path, container);
}

base::Result<Clip> decodeWithSystem(const base::NonRealtime& nrt, const char* path, Container container,
                                    const Limits& limits) {
    base::guard::check(base::guard::Violation::FileIo);
    countSystemEntry();
    const MediaFoundation& mf = mediaFoundation();
    if (mf.missing != nullptr) {
        return unsupported(mf.missing);
    }
    const Session session(mf);
    KEEL_TRY(session.status());
    return decodeInSession(mf, nrt, path, container, limits);
}

void replaceSystemCodecLibraries(const wchar_t* platform, const wchar_t* reader) noexcept {
    if (platform == nullptr || reader == nullptr) {
        gStandIn.store(nullptr, std::memory_order_release);
        return;
    }
    gStandInTable = load(platform, reader);
    gStandIn.store(&gStandInTable, std::memory_order_release);
}

} // namespace detail

} // namespace keel::audiofile
