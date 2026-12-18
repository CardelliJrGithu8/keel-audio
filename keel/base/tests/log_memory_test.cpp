#include <keel/base/assert.hpp>
#include <keel/base/log.hpp>
#include <keel/base/memory.hpp>
#include <keel/testing/test.hpp>

#include <atomic>
#include <cstdint>
#include <string>

using namespace keel::base;

namespace {

struct Capture {
    std::string last;
    LogLevel lastLevel = LogLevel::Trace;
    int count = 0;
};

void captureSink(LogLevel level, std::string_view message, void* context) noexcept {
    auto* capture = static_cast<Capture*>(context);
    capture->last.assign(message.data(), message.size());
    capture->lastLevel = level;
    ++capture->count;
}

struct SinkScope {
    explicit SinkScope(Capture& capture) noexcept {
        setLogSink(&captureSink, &capture);
        setLogLevel(LogLevel::Trace);
    }
    ~SinkScope() noexcept {
        setLogSink(nullptr, nullptr);
        setLogLevel(LogLevel::Info);
    }
};

std::atomic<int> gAssertCount{0};

void countingAssertHandler(const char* /*kind*/, const char* /*expression*/, const char* /*file*/,
                           int /*line*/) noexcept KEEL_RT {
    gAssertCount.fetch_add(1, std::memory_order_relaxed);
}

struct AssertRecorder {
    AssertRecorder() noexcept {
        gAssertCount.store(0);
        setAssertHandler(&countingAssertHandler);
    }
    ~AssertRecorder() noexcept { setAssertHandler(nullptr); }
    [[nodiscard]] int count() const noexcept { return gAssertCount.load(); }
};

} // namespace

KEEL_TEST(log_formats_and_filters) {
    const NonRealtime nrt;
    Capture capture;
    SinkScope scope(capture);
    logf(nrt, LogLevel::Info, "block {} of {} frames", 3, 512);
    KEEL_CHECK_EQ(capture.count, 1);
    KEEL_CHECK_EQ(capture.last, std::string("block 3 of 512 frames"));
    KEEL_CHECK(capture.lastLevel == LogLevel::Info);

    setLogLevel(LogLevel::Warning);
    logf(nrt, LogLevel::Debug, "dropped");
    KEEL_CHECK_EQ(capture.count, 1);
    log(nrt, LogLevel::Error, "kept");
    KEEL_CHECK_EQ(capture.count, 2);
    KEEL_CHECK_EQ(capture.last, std::string("kept"));
    KEEL_CHECK_EQ(std::string_view{logLevelName(LogLevel::Warning)}, std::string_view{"warning"});
}

KEEL_TEST(aligned_alloc_honours_alignment_and_zeroes) {
    const NonRealtime nrt;
    void* block = alignedAlloc(nrt, 1000, 256);
    KEEL_REQUIRE(block != nullptr);
    KEEL_CHECK_EQ(reinterpret_cast<std::uintptr_t>(block) % 256u, std::uintptr_t{0});
    const auto* bytes = static_cast<const unsigned char*>(block);
    bool allZero = true;
    for (std::size_t i = 0; i < 1000; ++i) {
        allZero = allZero && bytes[i] == 0;
    }
    KEEL_CHECK(allZero);
    alignedFree(block);
    alignedFree(nullptr);

    {
        // A non-power-of-two alignment is a precondition violation (reported through the assert
        // handler in checked builds) and yields nullptr.
        AssertRecorder recorder;
        KEEL_CHECK(alignedAlloc(nrt, 16, 24) == nullptr);
        KEEL_CHECK_EQ(recorder.count(), KEEL_CHECKS_ENABLED ? 1 : 0);
    }

    UniqueAligned<float[]> samples = allocateAlignedArray<float>(nrt, 1024);
    KEEL_REQUIRE(samples != nullptr);
    KEEL_CHECK_EQ(reinterpret_cast<std::uintptr_t>(samples.get()) % KEEL_CACHE_LINE_SIZE, std::uintptr_t{0});
    samples[1023] = 1.0f;
    KEEL_CHECK_EQ(alignUp(65, 64), std::size_t{128});
    KEEL_CHECK(isPowerOfTwo(64));
    KEEL_CHECK(!isPowerOfTwo(96));
}
