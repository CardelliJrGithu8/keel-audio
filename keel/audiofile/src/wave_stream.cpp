#include <keel/audiofile/wave_stream.hpp>

#include "containers.hpp"
#include "cursor.hpp"

#include <keel/base/rt_guard.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <new>

namespace keel::audiofile {
namespace {

using base::BaseError;
using base::baseError;
constexpr Info kEmptyInfo{};

// A plain loop rather than std::fill_n: under the fuzz preset's coverage instrumentation the library's
// fill reaches memcmp, which Clang cannot infer nonblocking, and the realtime reads below call this.
void silence(audio::View<float> out) noexcept {
    const uint32_t frames = out.numFrames();
    for (uint32_t c = 0; c < out.numChannels() && frames != 0; ++c) {
        float* samples = out.data(c);
        for (uint32_t i = 0; i < frames; ++i) {
            samples[i] = 0.0f;
        }
    }
}

base::Status readAt(base::File& file, uint64_t offset, std::span<std::byte> bytes) noexcept {
    KEEL_TRY(file.seek(offset));
    while (!bytes.empty()) {
        auto got = file.read(bytes);
        KEEL_TRY(got);
        if (got.value() == 0) {
            return baseError(BaseError::Io, "WAVE file became shorter than its declared data");
        }
        bytes = bytes.subspan(got.value());
    }
    return {};
}

// Parse only a fixed-size fmt prefix. Extra format bytes and unknown chunks are skipped on disk.
base::Result<Info> formatInfo(std::span<const std::byte> bytes, uint32_t chunkBytes) noexcept {
    detail::Cursor c(bytes);
    uint16_t tag = 0, channels = 0, bits = 0, alignment = 0;
    uint32_t rate = 0, byteRate = 0;
    if (!c.u16le(tag) || !c.u16le(channels) || !c.u32le(rate) || !c.u32le(byteRate)
        || !c.u16le(alignment) || !c.u16le(bits)) {
        return baseError(BaseError::Corrupt, "short WAVE fmt chunk");
    }
    if (tag == 0xfffe) {
        uint16_t extra = 0, validBits = 0;
        uint32_t mask = 0, subTag = 0;
        if (!c.u16le(extra) || !c.u16le(validBits) || !c.u32le(mask) || !c.u32le(subTag)
            || extra < 22 || uint32_t{18} + extra > chunkBytes || bytes.size() < 40) {
            return baseError(BaseError::Corrupt, "short extensible WAVE format");
        }
        constexpr uint8_t guidTail[] = {0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71};
        for (size_t i = 0; i < sizeof(guidTail); ++i) {
            if (bytes[28 + i] != static_cast<std::byte>(guidTail[i])) {
                return baseError(BaseError::Unsupported, "unknown WAVE subformat GUID");
            }
        }
        if (validBits != bits || (subTag != 1 && subTag != 3)) {
            return baseError(BaseError::Unsupported, "streaming needs full-width PCM or IEEE float");
        }
        tag = static_cast<uint16_t>(subTag);
    }
    const bool pcm = tag == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32);
    const bool floating = tag == 3 && (bits == 32 || bits == 64);
    if (!pcm && !floating) {
        return baseError(BaseError::Unsupported, "unsupported streaming WAVE coding");
    }
    const uint64_t frameBytes = uint64_t{channels} * (bits / 8u);
    if (channels == 0 || rate == 0 || alignment != frameBytes || byteRate != frameBytes * rate) {
        return baseError(BaseError::Corrupt, "inconsistent WAVE rate or block alignment");
    }
    Info info;
    info.container = Container::Wave;
    info.sampleType = pcm ? SampleType::PcmInteger : SampleType::Float;
    info.sampleRate = rate;
    info.channels = channels;
    info.bitsPerSample = bits;
    return info;
}

} // namespace

base::Status WaveReader::open(const base::NonRealtime& nrt, const char* path, WaveReadLimits limits) noexcept {
    base::guard::check(base::guard::Violation::FileIo);
    if (path == nullptr || limits.maxChannels == 0 || limits.maxChannels > 64
        || limits.maxReadFrames == 0 || limits.maxReadFrames > (1u << 20)
        || limits.maxHeaderChunks == 0 || limits.maxHeaderChunks > (1u << 20)) {
        return baseError(BaseError::InvalidArgument, "invalid streaming WAVE limits or path");
    }
    WaveReader candidate;
    KEEL_TRY(candidate.file_.open(nrt, path, base::File::Mode::Read));
    auto size = candidate.file_.size();
    KEEL_TRY(size);
    if (size.value() > limits.maxFileBytes) {
        return baseError(BaseError::Capacity, "WAVE exceeds file limit");
    }
    if (size.value() < 12) {
        return baseError(BaseError::Corrupt, "short RIFF header");
    }
    std::array<std::byte, 40> bytes{};
    KEEL_TRY(readAt(candidate.file_, 0, std::span(bytes).first(12)));
    detail::Cursor riff(std::span<const std::byte>(bytes).first(12));
    uint32_t tag = 0, declared = 0, kind = 0;
    (void)riff.tag(tag); (void)riff.u32le(declared); (void)riff.tag(kind);
    if (tag != detail::fourcc("RIFF") || kind != detail::fourcc("WAVE")) {
        return baseError(BaseError::Unsupported, "streaming currently requires RIFF/WAVE (not RF64)");
    }
    const uint64_t end = uint64_t{declared} + 8;
    if (end < 12 || end > size.value()) {
        return baseError(BaseError::Corrupt, "RIFF size extends beyond file");
    }
    uint64_t at = 12, dataBytes = 0;
    uint32_t chunks = 0;
    bool haveFormat = false, haveData = false;
    while (at < end) {
        if (++chunks > limits.maxHeaderChunks) {
            return baseError(BaseError::Capacity, "WAVE chunk-count limit exceeded");
        }
        if (end - at < 8) {
            return baseError(BaseError::Corrupt, "partial WAVE chunk header");
        }
        KEEL_TRY(readAt(candidate.file_, at, std::span(bytes).first(8)));
        detail::Cursor chunk(std::span<const std::byte>(bytes).first(8));
        uint32_t id = 0, length = 0;
        (void)chunk.tag(id); (void)chunk.u32le(length);
        at += 8;
        const uint64_t padded = uint64_t{length} + (length & 1u);
        if (padded > end - at) {
            return baseError(BaseError::Corrupt, "WAVE chunk or padding extends beyond RIFF");
        }
        if (id == detail::fourcc("fmt ")) {
            if (haveFormat) {
                return baseError(BaseError::Corrupt, "duplicate WAVE fmt chunk");
            }
            const size_t prefix = std::min<size_t>(length, bytes.size());
            KEEL_TRY(readAt(candidate.file_, at, std::span(bytes).first(prefix)));
            auto info = formatInfo(std::span<const std::byte>(bytes).first(prefix), length);
            KEEL_TRY(info);
            candidate.info_ = info.value();
            haveFormat = true;
        } else if (id == detail::fourcc("data")) {
            if (haveData) {
                return baseError(BaseError::Corrupt, "multiple WAVE data chunks are unsupported");
            }
            candidate.dataOffset_ = at;
            dataBytes = length;
            haveData = true;
        }
        at += padded;
    }
    if (!haveFormat || !haveData) {
        return baseError(BaseError::Corrupt, "WAVE requires fmt and data chunks");
    }
    if (candidate.info_.channels > limits.maxChannels) {
        return baseError(BaseError::Capacity, "WAVE channel limit exceeded");
    }
    candidate.frameBytes_ = candidate.info_.channels * (candidate.info_.bitsPerSample / 8u);
    if (dataBytes % candidate.frameBytes_ != 0) {
        return baseError(BaseError::Corrupt, "partial frame in WAVE data");
    }
    candidate.info_.frames = dataBytes / candidate.frameBytes_;
    candidate.scratchBytes_ = uint64_t{candidate.frameBytes_} * limits.maxReadFrames;
    if (candidate.scratchBytes_ > limits.maxScratchBytes) {
        return baseError(BaseError::Capacity, "WAVE scratch limit exceeded");
    }
    candidate.scratch_ = base::allocateAlignedArray<std::byte>(nrt, static_cast<size_t>(candidate.scratchBytes_));
    if (!candidate.scratch_) {
        return baseError(BaseError::OutOfMemory, "WAVE scratch allocation failed");
    }
    candidate.limits_ = limits;
    *this = std::move(candidate);
    return {};
}

base::Result<uint32_t> WaveReader::read(const base::NonRealtime& /*nrt*/, uint64_t firstFrame,
                                      audio::View<float> destination) noexcept {
    base::guard::check(base::guard::Violation::FileIo);
    silence(destination);
    if (!isOpen()) {
        return baseError(BaseError::NotPrepared, "WAVE reader is not open");
    }
    if (destination.numChannels() != info_.channels || destination.numFrames() > limits_.maxReadFrames) {
        return baseError(BaseError::InvalidArgument, "WAVE destination shape exceeds prepared limits");
    }
    if (firstFrame >= info_.frames || destination.numFrames() == 0) {
        return uint32_t{0};
    }
    const auto frames = static_cast<uint32_t>(std::min<uint64_t>(info_.frames - firstFrame, destination.numFrames()));
    const auto count = static_cast<size_t>(frames) * frameBytes_;
    KEEL_TRY(readAt(file_, dataOffset_ + firstFrame * frameBytes_, {scratch_.get(), count}));
    detail::Layout layout;
    layout.info = info_;
    layout.samples = {scratch_.get(), count};
    layout.bytesPerSample = info_.bitsPerSample / 8u;
    layout.coding = info_.sampleType == SampleType::Float
        ? (info_.bitsPerSample == 32 ? detail::Coding::Float32 : detail::Coding::Float64)
        : (info_.bitsPerSample == 8 ? detail::Coding::PcmUnsigned : detail::Coding::PcmSigned);
    detail::convertSamples(layout, destination.slice(0, frames));
    return frames;
}

struct WavePageCache::Impl {
    // Only the reader writes firstFrame; only the worker writes result/audio. Neither accesses
    // payload after release-publication. Requested->Loading CAS is the worker ownership transfer;
    // Ready acquire transfers it back. Reader never changes a Requested or Loading slot.
    enum State : uint32_t { Empty, Requested, Loading, Ready };
    struct Slot {
        std::atomic<uint32_t> state{Empty};
        uint64_t firstFrame = 0;
        base::Error error{};
        audio::Buffer<float> audio;
    };
    static_assert(std::atomic<uint32_t>::is_always_lock_free);
    WaveReader reader;
    WaveCacheConfig config;
    std::unique_ptr<Slot[]> slots;
    std::array<uint32_t, 64> recency{}; // oldest first; audio reader only, no clock/wraparound
    uint32_t nextService = 0; // worker only
    uint64_t bytes = 0;

    void touch(const Slot& slot) noexcept {
        const auto index = static_cast<uint32_t>(&slot - slots.get());
        uint32_t position = 0;
        while (position < config.pages && recency[position] != index) { ++position; }
        for (; position + 1 < config.pages; ++position) { recency[position] = recency[position + 1]; }
        recency[config.pages - 1] = index;
    }

    Slot* find(uint64_t firstFrame) noexcept {
        for (uint32_t i = 0; i < config.pages; ++i) {
            Slot& slot = slots[i];
            if (slot.state.load(std::memory_order_acquire) != Empty && slot.firstFrame == firstFrame) {
                return &slot;
            }
        }
        return nullptr;
    }
};

WavePageCache::WavePageCache() noexcept = default;
WavePageCache::~WavePageCache() noexcept = default;
WavePageCache::WavePageCache(WavePageCache&&) noexcept = default;
WavePageCache& WavePageCache::operator=(WavePageCache&&) noexcept = default;

base::Status WavePageCache::prepare(const base::NonRealtime& nrt, const char* path, WaveCacheConfig config) noexcept {
    base::guard::check(base::guard::Violation::FileIo);
    if (config.pages == 0 || config.pages > 64) {
        return baseError(BaseError::InvalidArgument, "WAVE cache needs 1..64 pages");
    }
    auto candidate = std::unique_ptr<Impl>(new (std::nothrow) Impl);
    if (!candidate) {
        return baseError(BaseError::OutOfMemory, "WAVE cache allocation failed");
    }
    KEEL_TRY(candidate->reader.open(nrt, path, config.reader));
    candidate->config = config;
    const uint64_t channels = candidate->reader.info().channels;
    const uint64_t pageBytes = base::alignUp(sizeof(float*) * static_cast<size_t>(channels), audio::Buffer<float>::kAlignment)
        + base::alignUp(config.reader.maxReadFrames, audio::Buffer<float>::kAlignment / sizeof(float)) * channels * sizeof(float);
    const uint64_t cacheBytes = (pageBytes + sizeof(Impl::Slot)) * config.pages;
    if (cacheBytes > config.maxCacheBytes) {
        return baseError(BaseError::Capacity, "WAVE page-cache memory limit exceeded");
    }
    candidate->slots.reset(new (std::nothrow) Impl::Slot[config.pages]);
    if (!candidate->slots) {
        return baseError(BaseError::OutOfMemory, "WAVE slot allocation failed");
    }
    for (uint32_t i = 0; i < config.pages; ++i) {
        candidate->recency[i] = i;
        auto& buffer = candidate->slots[i].audio;
        buffer = audio::Buffer<float>(nrt, static_cast<uint32_t>(channels), config.reader.maxReadFrames);
        if (!buffer.valid()) {
            return baseError(BaseError::OutOfMemory, "WAVE page allocation failed");
        }
    }
    candidate->bytes = cacheBytes + candidate->reader.scratchBytes();
    impl_ = std::move(candidate);
    return {};
}

const Info& WavePageCache::info() const noexcept {
    return impl_ ? impl_->reader.info() : kEmptyInfo;
}

uint64_t WavePageCache::bufferBytes() const noexcept { return impl_ ? impl_->bytes : 0; }

bool WavePageCache::request(uint64_t frame) noexcept KEEL_RT {
    if (!impl_ || frame >= info().frames) {
        return false;
    }
    auto& p = *impl_;
    const uint64_t first = frame - frame % p.config.reader.maxReadFrames;
    if (auto* found = p.find(first)) {
        p.touch(*found);
        return true;
    }
    for (uint32_t i = 0; i < p.config.pages; ++i) {
        const uint32_t index = p.recency[i];
        auto& slot = p.slots[index];
        const uint32_t state = slot.state.load(std::memory_order_acquire);
        if (state == Impl::Empty || state == Impl::Ready) {
            slot.firstFrame = first;
            slot.state.store(Impl::Requested, std::memory_order_release);
            p.touch(slot);
            return true;
        }
    }
    return false;
}

WaveCacheRead WavePageCache::read(uint64_t firstFrame, audio::View<float> destination) noexcept KEEL_RT {
    silence(destination);
    WaveCacheRead result;
    if (!impl_) {
        result.error = baseError(BaseError::NotPrepared, "WAVE cache is not prepared");
        return result;
    }
    auto& p = *impl_;
    if (destination.numChannels() != info().channels) {
        result.error = baseError(BaseError::InvalidArgument, "WAVE cache channel mismatch");
        return result;
    }
    uint32_t output = 0;
    while (output < destination.numFrames() && firstFrame < info().frames) {
        const auto offset = static_cast<uint32_t>(firstFrame % p.config.reader.maxReadFrames);
        const uint32_t frames = static_cast<uint32_t>(std::min<uint64_t>(
            std::min(destination.numFrames() - output, p.config.reader.maxReadFrames - offset), info().frames - firstFrame));
        auto* slot = p.find(firstFrame - offset);
        if (slot != nullptr && slot->state.load(std::memory_order_acquire) == Impl::Ready && !slot->error.isSet()) {
            for (uint32_t c = 0; c < destination.numChannels(); ++c) {
                std::copy_n(slot->audio.view().data(c) + offset, frames, destination.data(c) + output);
            }
            result.copiedFrames += frames;
            p.touch(*slot);
        } else {
            result.missingFrames += frames;
            if (slot != nullptr && slot->state.load(std::memory_order_acquire) == Impl::Ready) {
                if (!result.error.isSet()) { result.error = slot->error; }
            } else {
                (void)request(firstFrame);
            }
        }
        output += frames;
        firstFrame += frames; // bounded by file length, even for UINT64_MAX input
    }
    return result;
}

uint32_t WavePageCache::service(const base::NonRealtime& nrt, uint32_t maxPages) noexcept {
    base::guard::check(base::guard::Violation::FileIo);
    if (!impl_ || maxPages == 0) { return 0; }
    auto& p = *impl_;
    uint32_t done = 0;
    for (uint32_t visited = 0; visited < p.config.pages && done < maxPages; ++visited) {
        auto& slot = p.slots[p.nextService];
        p.nextService = (p.nextService + 1) % p.config.pages;
        uint32_t expected = Impl::Requested;
        if (slot.state.compare_exchange_strong(expected, Impl::Loading, std::memory_order_acquire, std::memory_order_relaxed)) {
            auto result = p.reader.read(nrt, slot.firstFrame, slot.audio.view());
            slot.error = result.error();
            slot.state.store(Impl::Ready, std::memory_order_release);
            ++done;
        }
    }
    return done;
}

} // namespace keel::audiofile
