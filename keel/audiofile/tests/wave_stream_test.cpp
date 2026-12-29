#include <keel/audiofile/wave_stream.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <string>
#include <thread>
#include <vector>

using namespace keel;
using namespace keel::audiofile;

namespace {
using Bytes = std::vector<std::byte>;
void le(Bytes& b, uint64_t v, unsigned n) {
    for (unsigned i = 0; i < n; ++i) { b.push_back(static_cast<std::byte>((v >> (i * 8)) & 255)); }
}
void tag(Bytes& b, const char* s) { for (int i = 0; i < 4; ++i) { b.push_back(static_cast<std::byte>(s[i])); } }
void patch(Bytes& b, size_t at, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) { b[at + i] = static_cast<std::byte>((v >> (i * 8)) & 255); }
}
float signal(uint32_t f, uint32_t c) {
    // Distinct page/channel values, exactly representable at every tested depth.
    return static_cast<float>(static_cast<int>((f * 13 + c * 17) % 127) - 63) / 128.0f;
}
Bytes wave(uint16_t bits = 32, bool floating = true, bool extensible = false, uint32_t frames = 4099) {
    Bytes b;
    tag(b, "RIFF"); le(b, 0, 4); tag(b, "WAVE");
    tag(b, "fmt "); le(b, extensible ? 40 : 16, 4);
    const uint16_t code = floating ? 3 : 1;
    le(b, extensible ? 0xfffe : code, 2); le(b, 2, 2); le(b, 48000, 4);
    le(b, 48000u * 2 * (bits / 8), 4); le(b, 2u * (bits / 8), 2); le(b, bits, 2);
    if (extensible) {
        le(b, 22, 2); le(b, bits, 2); le(b, 3, 4); le(b, code, 4);
        for (const unsigned v : {0u, 0u, 0x10u, 0u, 0x80u, 0u, 0u, 0xaau, 0u, 0x38u, 0x9bu, 0x71u}) { le(b, v, 1); }
    }
    tag(b, "JUNK"); le(b, 1, 4); le(b, 23, 1); le(b, 0, 1);
    tag(b, "data"); le(b, uint64_t{frames} * 2 * (bits / 8), 4);
    for (uint32_t f = 0; f < frames; ++f) {
        for (uint32_t c = 0; c < 2; ++c) {
            const float sample = signal(f, c);
            if (floating && bits == 32) { le(b, std::bit_cast<uint32_t>(sample), 4); }
            else if (floating) { le(b, std::bit_cast<uint64_t>(static_cast<double>(sample)), 8); }
            else if (bits == 8) { le(b, static_cast<uint8_t>(sample * 128 + 128), 1); }
            else { le(b, static_cast<uint64_t>(static_cast<int64_t>(static_cast<double>(sample) * static_cast<double>(1ull << (bits - 1)))), bits / 8); }
        }
    }
    patch(b, 4, static_cast<uint32_t>(b.size() - 8));
    return b;
}

struct Temp {
    std::filesystem::path path;
    std::string name;
    Temp() {
        static std::atomic<unsigned> serial{0};
        path = std::filesystem::temp_directory_path() / ("keel-wave-stream-"
            + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-"
            + std::to_string(serial.fetch_add(1)) + ".wav");
        name = path.string();
    }
    ~Temp() { std::error_code e; std::filesystem::remove(path, e); }
};

bool zero(audio::View<float> v) {
    for (uint32_t c = 0; c < v.numChannels(); ++c) {
        for (float x : v.channel(c)) { if (x != 0.0f) { return false; } }
    }
    return true;
}
WaveCacheConfig smallCache() {
    WaveCacheConfig config;
    config.pages = 3;
    config.reader.maxReadFrames = 17;
    return config;
}

/// When a reader that waits on the cache's worker stops. It stops at its hit target, and fails only
/// a hang: thirty seconds without a new hit, which correct code cannot cause however loaded the
/// machine is, since Windows runs a ready thread it has starved for about four seconds. Load slows
/// the worker enormously. COLLISION's gate on 2026-10-13, with five gates in flight, saw 58 hits a
/// second where about 50 000 are usual, and the fixed two-minute deadline these tests had then
/// failed correct code at 6946 hits of 10 000. So past two minutes a run that is still making
/// progress stops short, says how far it got, and is judged on every hit it read.
class HitGuard {
public:
    explicit HitGuard(uint32_t target) : target_(target) {}

    /// Whether to read again, given the hits so far.
    [[nodiscard]] bool more(uint32_t hits) {
        const auto now = Clock::now();
        if (hits != seen_) {
            seen_ = hits;
            lastHit_ = now;
        }
        if (hits >= target_) {
            return false;
        }
        hung_ = now - lastHit_ > std::chrono::seconds(30);
        outOfTime_ = !hung_ && now - start_ > std::chrono::seconds(120);
        return !hung_ && !outOfTime_;
    }
    /// Thirty seconds went by without a hit.
    [[nodiscard]] bool hung() const { return hung_; }
    /// Whether `hits` is all a test may require: the target, or what a loaded machine allowed in the
    /// time. Never fewer for any other reason.
    [[nodiscard]] bool enough(uint32_t hits) const { return hits == target_ || outOfTime_; }
    void report(const char* what, uint32_t hits) const {
        std::printf("  %s: %u of %u hits in %.1f s%s\n", what, hits, target_,
                    std::chrono::duration<double>(Clock::now() - start_).count(),
                    hung_ ? ", then none for 30 s: a hang" : outOfTime_ ? ", stopped short by a loaded machine" : "");
    }

private:
    using Clock = std::chrono::steady_clock;
    uint32_t target_;
    uint32_t seen_ = 0;
    Clock::time_point start_ = Clock::now();
    Clock::time_point lastHit_ = start_;
    bool hung_ = false;
    bool outOfTime_ = false;
};
} // namespace

KEEL_TEST(audiofile_stream_ranges_match_resident_and_exact_samples) {
    base::NonRealtime nrt;
    for (const bool extensible : {false, true}) {
        struct Format { uint16_t bits; bool floating; };
        for (const auto [bits, floating] : std::array<Format, 6>{{{8, false}, {16, false},
                 {24, false}, {32, false}, {32, true}, {64, true}}}) {
            Temp file;
            auto bytes = wave(bits, floating, extensible);
            KEEL_REQUIRE(base::writeFile(nrt, file.name.c_str(), bytes).ok());
            auto resident = decode(nrt, bytes);
            KEEL_REQUIRE(resident.ok());
            WaveReader reader;
            WaveReadLimits limits; limits.maxReadFrames = 67;
            KEEL_REQUIRE(reader.open(nrt, file.name.c_str(), limits).ok());
            KEEL_CHECK_EQ(reader.info().frames, 4099ull);
            KEEL_CHECK_EQ(reader.scratchBytes(), 67ull * 2 * (bits / 8));
            audio::Buffer<float> out(nrt, 2, 71);
            for (uint64_t first : {1000ull, 0ull, 1ull, 17ull, 511ull, 4099ull, ~0ull}) {
                const auto result = reader.read(nrt, first, out.view().slice(2, 67));
                KEEL_REQUIRE(result.ok());
                const uint32_t count = first >= 4099 ? 0 : static_cast<uint32_t>(std::min<uint64_t>(67, 4099 - first));
                KEEL_CHECK_EQ(result.value(), count);
                for (uint32_t c = 0; c < 2; ++c) {
                    for (uint32_t f = 0; f < 67; ++f) {
                        const float expected = f < count ? resident.value().samples.view().at(c, static_cast<uint32_t>(first) + f) : 0;
                        KEEL_CHECK_EQ(out.view().at(c, f + 2), expected);
                        if (f < count) { KEEL_CHECK_EQ(expected, signal(static_cast<uint32_t>(first) + f, c)); }
                    }
                }
            }
            KEEL_CHECK(reader.read(nrt, 0, out.view(0)).ok());
            KEEL_CHECK_FALSE(reader.read(nrt, 0, out.view()).ok());
            KEEL_CHECK(zero(out.view()));
            KEEL_CHECK_FALSE(reader.open(nrt, nullptr).ok());
            KEEL_CHECK(reader.isOpen()); // failed replacement preserves the original
        }
    }
}

KEEL_TEST(audiofile_stream_rejects_malformed_headers_and_limits) {
    base::NonRealtime nrt;
    Temp file;
    const auto original = wave();
    WaveReader reader;
    auto refuses = [&](Bytes bytes, base::BaseError code) {
        if (!base::writeFile(nrt, file.name.c_str(), bytes).ok()) { return false; }
        auto result = reader.open(nrt, file.name.c_str());
        return !result.ok() && result.error().is(code);
    };
    auto bytes = original; bytes.pop_back(); KEEL_CHECK(refuses(bytes, base::BaseError::Corrupt));
    bytes = original; patch(bytes, 16, 0xffffffff); KEEL_CHECK(refuses(bytes, base::BaseError::Corrupt));
    bytes = original; patch(bytes, 4, 5); KEEL_CHECK(refuses(bytes, base::BaseError::Corrupt));
    bytes = original; bytes[32] = std::byte{1}; KEEL_CHECK(refuses(bytes, base::BaseError::Corrupt));
    bytes = original; bytes[28] = std::byte{1}; KEEL_CHECK(refuses(bytes, base::BaseError::Corrupt));
    bytes = original; bytes[20] = std::byte{2}; KEEL_CHECK(refuses(bytes, base::BaseError::Unsupported));
    bytes = original; bytes[0] = std::byte{'R'}; bytes[1] = std::byte{'F'}; bytes[2] = std::byte{'6'}; bytes[3] = std::byte{'4'};
    KEEL_CHECK(refuses(bytes, base::BaseError::Unsupported));
    bytes = wave(24, false, true); bytes[48] = std::byte{1}; KEEL_CHECK(refuses(bytes, base::BaseError::Unsupported));
    bytes = wave(24, false, true); bytes[38] = std::byte{20}; KEEL_CHECK(refuses(bytes, base::BaseError::Unsupported));
    bytes = original; tag(bytes, "data"); le(bytes, 0, 4); patch(bytes, 4, static_cast<uint32_t>(bytes.size() - 8));
    KEEL_CHECK(refuses(bytes, base::BaseError::Corrupt));
    bytes = original; patch(bytes, 50, 4099 * 8 - 1); KEEL_CHECK(refuses(bytes, base::BaseError::Corrupt));
    KEEL_REQUIRE(base::writeFile(nrt, file.name.c_str(), original).ok());
    for (int kind = 0; kind < 4; ++kind) {
        WaveReadLimits limits;
        if (kind == 0) { limits.maxScratchBytes = 1; }
        if (kind == 1) { limits.maxHeaderChunks = 2; }
        if (kind == 2) { limits.maxFileBytes = 20; }
        if (kind == 3) { limits.maxChannels = 1; }
        auto result = reader.open(nrt, file.name.c_str(), limits);
        KEEL_CHECK_FALSE(result.ok()); KEEL_CHECK(result.error().is(base::BaseError::Capacity));
    }
    WaveCacheConfig config = smallCache(); config.maxCacheBytes = 1;
    WavePageCache cache;
    KEEL_CHECK(cache.prepare(nrt, file.name.c_str(), config).error().is(base::BaseError::Capacity));
    config = smallCache(); config.pages = 65;
    KEEL_CHECK(cache.prepare(nrt, file.name.c_str(), config).error().is(base::BaseError::InvalidArgument));
}

KEEL_TEST(audiofile_stream_cache_starvation_eviction_and_offline_partitions) {
    base::NonRealtime nrt;
    Temp file;
    KEEL_REQUIRE(base::writeFile(nrt, file.name.c_str(), wave()).ok());
    WavePageCache cache;
    const auto config = smallCache();
    KEEL_REQUIRE(cache.prepare(nrt, file.name.c_str(), config).ok());
    const uint64_t storage = cache.bufferBytes();
    KEEL_CHECK(4099ull * 2 * sizeof(float) > storage * 10); // file payload >10x all reported cache buffers
    audio::Buffer<float> out(nrt, 2, 31);
    auto miss = cache.read(0, out.view());
    KEEL_CHECK_EQ(miss.missingFrames, 31u); KEEL_CHECK(zero(out.view()));
    KEEL_CHECK(cache.request(1000));
    KEEL_CHECK_FALSE(cache.request(500)); // three requests outstanding
    KEEL_CHECK_EQ(cache.service(nrt, 0), 0u);
    KEEL_CHECK_EQ(cache.service(nrt, 99), 3u);
    auto hit = cache.read(0, out.view());
    KEEL_CHECK_EQ(hit.copiedFrames, 31u); KEEL_CHECK_EQ(hit.missingFrames, 0u);
    KEEL_CHECK(cache.request(500)); // an old ready page can now be reused
    KEEL_CHECK_EQ(cache.service(nrt), 1u);
    KEEL_CHECK_FALSE(cache.request(~0ull));
    KEEL_CHECK_EQ(cache.read(~0ull, out.view()).missingFrames, 0u); KEEL_CHECK(zero(out.view()));

    // Explicit offline discipline: preload every page of each block, then read. No retry-until-hit
    // or wall-clock dependence. All plans fit within the configured page count, including offsets.
    for (const uint32_t block : {1u, 7u, 17u, 31u}) {
        for (uint32_t first = 0; first < 4099; first += block) {
            const auto count = std::min(block, 4099u - first);
            for (uint32_t page = first / 17; page <= (first + count - 1) / 17; ++page) {
                KEEL_REQUIRE(cache.request(uint64_t{page} * 17));
            }
            (void)cache.service(nrt, config.pages);
            auto result = cache.read(first, out.view(count));
            KEEL_CHECK_EQ(result.copiedFrames, count); KEEL_CHECK_EQ(result.missingFrames, 0u);
            KEEL_CHECK_FALSE(result.error.isSet());
            for (uint32_t c = 0; c < 2; ++c) {
                for (uint32_t f = 0; f < count; ++f) { KEEL_CHECK_EQ(out.view().at(c, f), signal(first + f, c)); }
            }
        }
    }
    KEEL_CHECK_EQ(cache.bufferBytes(), storage);
    KEEL_REQUIRE(cache.request(4097));
    (void)cache.service(nrt, 3);
    auto tail = cache.read(4097, out.view());
    KEEL_CHECK_EQ(tail.copiedFrames, 2u); KEEL_CHECK_EQ(tail.missingFrames, 0u);
    KEEL_CHECK(zero(out.view().slice(2, 29)));
    WavePageCache moved(std::move(cache));
    KEEL_CHECK_EQ(moved.info().frames, 4099ull);
    KEEL_CHECK_FALSE(cache.request(0));
    KEEL_CHECK_FALSE(moved.prepare(nrt, nullptr, config).ok());
    KEEL_CHECK_EQ(moved.info().frames, 4099ull);
}

KEEL_TEST(audiofile_stream_cache_preserves_recent_prefetch_hits) {
    base::NonRealtime nrt;
    Temp file;
    KEEL_REQUIRE(base::writeFile(nrt, file.name.c_str(), wave()).ok());
    WavePageCache cache;
    KEEL_REQUIRE(cache.prepare(nrt, file.name.c_str(), smallCache()).ok());
    for (uint32_t page : {0u, 1u, 2u}) { KEEL_REQUIRE(cache.request(page * 17)); }
    KEEL_CHECK_EQ(cache.service(nrt, 3), 3u);
    // Retain an already-ready page while asking for two different ones. A cache hit is a use;
    // simple round-robin replacement would evict page 0 on the next request.
    for (uint32_t page : {0u, 3u, 4u}) { KEEL_REQUIRE(cache.request(page * 17)); }
    KEEL_CHECK_EQ(cache.service(nrt, 3), 2u);
    audio::Buffer<float> out(nrt, 2, 1);
    for (uint32_t page : {0u, 3u, 4u}) {
        const auto result = cache.read(page * 17, out.view());
        KEEL_CHECK_EQ(result.copiedFrames, 1u);
        KEEL_CHECK_EQ(out.view().at(0, 0), signal(page * 17, 0));
    }
}

KEEL_TEST(audiofile_stream_short_disk_reads_publish_errors_and_silence) {
    base::NonRealtime nrt;
    Temp file;
    KEEL_REQUIRE(base::writeFile(nrt, file.name.c_str(), wave()).ok());
    WavePageCache cache;
    KEEL_REQUIRE(cache.prepare(nrt, file.name.c_str(), smallCache()).ok());
    // External mutation is outside the supported lifetime contract. Still, a detected short read
    // must publish an error, never old scratch/page samples. Read beyond any stdio header buffer.
    std::error_code error;
    std::filesystem::resize_file(file.path, 54, error);
    KEEL_REQUIRE(!error);
    KEEL_REQUIRE(cache.request(1005));
    KEEL_CHECK_EQ(cache.service(nrt), 1u);
    audio::Buffer<float> out(nrt, 2, 5);
    for (int repeat = 0; repeat < 2; ++repeat) {
        const auto result = cache.read(1005, out.view());
        KEEL_CHECK_EQ(result.copiedFrames, 0u); KEEL_CHECK_EQ(result.missingFrames, 5u);
        KEEL_CHECK(result.error.is(base::BaseError::Io)); KEEL_CHECK(zero(out.view()));
    }
    KEEL_CHECK_EQ(cache.service(nrt), 0u); // failed page is sticky, no retry storm
    // A request is a use, not a retry: a voice that keeps prefetching the page keeps it failed.
    // Only eviction or preparing the file again reads it again (docs/AUDIO_FILES.md).
    KEEL_REQUIRE(cache.request(1005));
    KEEL_CHECK_EQ(cache.service(nrt), 0u);
}

KEEL_TEST(audiofile_stream_cache_concurrent_seek_pressure_and_realtime_guard) {
    base::NonRealtime nrt;
    Temp file;
    KEEL_REQUIRE(base::writeFile(nrt, file.name.c_str(), wave()).ok());
    WavePageCache cache;
    KEEL_REQUIRE(cache.prepare(nrt, file.name.c_str(), smallCache()).ok());
    audio::Buffer<float> out(nrt, 2, 1);
    std::atomic<bool> stop{false};
    std::thread worker([&] {
        base::NonRealtime workerToken;
        while (!stop.load(std::memory_order_relaxed)) {
            (void)cache.service(workerToken, 3);
            std::this_thread::yield();
        }
    });
    uint32_t hits = 0;
    bool valid = true;
    HitGuard guard(10000);
    while (guard.more(hits)) {
        const uint32_t first = (hits * 619u) % 4099u;
        const auto result = cache.read(first, out.view());
        if (result.copiedFrames == 1) {
            valid = valid && out.view().at(0, 0) == signal(first, 0) && out.view().at(1, 0) == signal(first, 1);
            ++hits;
        } else {
            valid = valid && result.missingFrames == 1 && zero(out.view());
            std::this_thread::yield();
        }
        valid = valid && !result.error.isSet();
    }
    stop.store(true, std::memory_order_relaxed);
    worker.join(); // always join before assertions can terminate this test
    guard.report("concurrent seeks", hits);
    KEEL_CHECK(valid);
    KEEL_CHECK(!guard.hung());
    KEEL_CHECK(guard.enough(hits));
    // Includes hits, misses, full queues, zero-frame calls and far seeks. File/allocator guards
    // run only on the audio-reader thread; the worker has already stopped.
    KEEL_CHECK_REALTIME_SAFE("WAVE cache reader", [&]() noexcept {
        for (uint32_t i = 0; i < 1000; ++i) {
            (void)cache.read((i * 619u) % 4099u, out.view());
            (void)cache.request(i);
            (void)cache.read(~0ull, out.view(0));
        }
    });
}

KEEL_TEST(audiofile_stream_cache_never_retargets_a_page_the_worker_is_loading) {
    // ADR-0031: the reader replaces only Empty or Ready slots. The refusal check in the starvation
    // test covers a Requested slot. Nothing else reaches a Loading one, because the test above
    // waits for each hit before it asks for the next page. A reader that re-targeted a slot the
    // worker was decoding would not see an error: the worker would publish the page it read under
    // the new page's frame, and the next read would copy it as a hit. For that the Loading slot
    // must be the least recently used slot that is not pending when a request arrives, so this
    // reader asks for two new pages per pass, from eight pages over three slots, and never waits
    // for the last pair. The eight pages differ at every offset: signal() repeats every 127 frames
    // and their page indices differ by 29 to 203, none a multiple of 127.
    //
    // A tripwire, not a proof. It can catch the defect only while the reader and the worker run at
    // the same time on two cores, and correct code cannot fail it. The hit target keeps it from
    // passing without having looked; yielding on a miss lets a single core make progress.
    base::NonRealtime nrt;
    Temp file;
    KEEL_REQUIRE(base::writeFile(nrt, file.name.c_str(), wave()).ok());
    WavePageCache cache;
    KEEL_REQUIRE(cache.prepare(nrt, file.name.c_str(), smallCache()).ok());
    constexpr uint32_t kPage = 17;
    constexpr uint32_t kHitTarget = 500;
    std::array<uint64_t, 8> pages{};
    for (uint32_t i = 0; i < pages.size(); ++i) { pages[i] = uint64_t{i} * 29 * kPage; }
    audio::Buffer<float> out(nrt, 2, kPage);
    std::atomic<bool> stop{false};
    std::thread worker([&] {
        base::NonRealtime workerToken;
        while (!stop.load(std::memory_order_relaxed)) {
            (void)cache.service(workerToken, 3);
            std::this_thread::yield();
        }
    });
    uint32_t hits = 0, misses = 0, passes = 0, wrongHits = 0, badMisses = 0, errors = 0;
    HitGuard guard(kHitTarget);
    while (guard.more(hits)) {
        const uint64_t pair[] = {pages[(2 * passes) % 8], pages[(2 * passes + 1) % 8]};
        ++passes;
        for (const uint64_t first : pair) { (void)cache.request(first); } // a refusal is allowed
        for (const uint64_t first : pair) {
            // Stop at the target exactly: a pass reads two pages, and without this a pass that began
            // at 499 hits ended at 501 and failed the count below on correct code - under load, which
            // is what a four-leg gate on this machine is (the batch review measured 4 in ~350 pinned
            // runs before this line existed).
            if (hits == kHitTarget) {
                break;
            }
            const auto result = cache.read(first, out.view());
            errors += result.error.isSet() ? 1u : 0u;
            if (result.copiedFrames == kPage) {
                bool exact = true;
                for (uint32_t c = 0; c < 2; ++c) {
                    for (uint32_t f = 0; f < kPage; ++f) {
                        exact = exact && out.view().at(c, f) == signal(static_cast<uint32_t>(first) + f, c);
                    }
                }
                wrongHits += exact ? 0u : 1u;
                ++hits;
            } else {
                badMisses += result.copiedFrames == 0 && result.missingFrames == kPage && zero(out.view()) ? 0u : 1u;
                ++misses;
                std::this_thread::yield();
            }
        }
    }
    stop.store(true, std::memory_order_relaxed);
    worker.join(); // always join before assertions can terminate this test
    std::printf("  loading tripwire: %u page hits checked (%u frames each), %u misses, %u passes of two new pages\n",
                hits, kPage, misses, passes);
    guard.report("loading tripwire", hits);
    KEEL_CHECK(!guard.hung());
    KEEL_CHECK(guard.enough(hits));
    KEEL_CHECK_EQ(wrongHits, 0u);
    KEEL_CHECK_EQ(badMisses, 0u);
    KEEL_CHECK_EQ(errors, 0u);
}

KEEL_TEST(audiofile_stream_file_seek_checks_offset_and_recovers_after_eof) {
    base::NonRealtime nrt;
    Temp temp;
    const auto bytes = wave();
    KEEL_REQUIRE(base::writeFile(nrt, temp.name.c_str(), bytes).ok());
    base::File file;
    KEEL_CHECK_FALSE(file.seek(0).ok());
    KEEL_REQUIRE(file.open(nrt, temp.name.c_str(), base::File::Mode::Read).ok());
    KEEL_CHECK(file.seek(~0ull).error().is(base::BaseError::Capacity));
    KEEL_REQUIRE(file.seek(bytes.size() + 100).ok());
    std::array<std::byte, 4> out{};
    KEEL_CHECK_EQ(file.read(out).value(), size_t{0});
    KEEL_REQUIRE(file.seek(0).ok());
    KEEL_CHECK_EQ(file.read(out).value(), size_t{4});
    KEEL_CHECK(std::equal(out.begin(), out.end(), bytes.begin()));
}
