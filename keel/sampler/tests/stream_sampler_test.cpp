#include <keel/sampler/stream_sampler.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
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
namespace {
constexpr uint32_t kFrames = 20000;
float signal(uint64_t frame, uint32_t channel) {
    return static_cast<float>(static_cast<int>((frame * 13 + channel * 19) % 32749) - 16374) / 32768.0f;
}
events::NoteId note(int16_t key, int32_t id = -1) { return {id, 0, 0, key}; }
struct Fixture {
    std::filesystem::path path;
    std::string name;
    bool written = false;
    explicit Fixture(const base::NonRealtime& nrt) {
        static std::atomic<unsigned> serial{0};
        path = std::filesystem::temp_directory_path() / ("keel-sampler-"
            + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())
            + "-" + std::to_string(serial.fetch_add(1)) + ".wav");
        name = path.string();
        std::vector<std::byte> bytes;
        auto le = [&](uint64_t value, unsigned count) {
            for (unsigned i = 0; i < count; ++i) { bytes.push_back(static_cast<std::byte>((value >> (8 * i)) & 255)); }
        };
        auto tag = [&](const char* s) { for (int i = 0; i < 4; ++i) { le(static_cast<uint8_t>(s[i]), 1); } };
        tag("RIFF"); le(36 + kFrames * 8, 4); tag("WAVE");
        tag("fmt "); le(16, 4); le(3, 2); le(2, 2); le(48000, 4); le(384000, 4); le(8, 2); le(32, 2);
        tag("data"); le(kFrames * 8, 4);
        for (uint32_t f = 0; f < kFrames; ++f) {
            for (uint32_t c = 0; c < 2; ++c) { le(std::bit_cast<uint32_t>(signal(f, c)), 4); }
        }
        written = base::writeFile(nrt, name.c_str(), bytes).ok();
    }
    ~Fixture() { std::error_code error; std::filesystem::remove(path, error); }
};
sampler::Config config(uint32_t block = 64) {
    sampler::Config c;
    c.cache.pages = 1;
    c.cache.reader.maxReadFrames = 17;
    c.maxBlockFrames = block;
    c.attackFrames = 0;
    c.releaseFrames = 0;
    c.voices = 4;
    return c;
}
bool zero(audio::View<float> out) {
    for (uint32_t c = 0; c < out.numChannels(); ++c) {
        for (float f : out.channel(c)) { if (f != 0) { return false; } }
    }
    return true;
}

/// When a reader that waits on the sampler's worker stops: at its hit target, or as a hang after
/// thirty seconds without a new hit, which correct code cannot cause however loaded the machine is.
/// Past two minutes a run that is still making progress stops short and is judged on every hit it
/// read. The same guard as keel/audiofile's stream-cache tests, whose fixed deadline failed correct
/// code under load on 2026-10-13 (COLLISION's gate).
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

KEEL_TEST(sampler_exact_events_loops_and_release_envelopes) {
    base::NonRealtime nrt;
    Fixture file(nrt); KEEL_REQUIRE(file.written);
    sampler::StreamSampler player;
    auto cfg = config(); cfg.attackFrames = 4; cfg.releaseFrames = 4;
    const sampler::Region regions[] = {{60, 10, 15, true, 1}, {62, 4096, 4097, true, 1}};
    KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg, regions).ok());
    audio::Buffer<float> output(nrt, 2, 36);
    const events::Event score[] = {events::Event::makeNoteOn(3, note(60), 0.5f),
        events::Event::makeNoteOn(7, note(62), 0.25f), events::Event::makeNoteOff(11, note(60)),
        events::Event::makeNoteChoke(20, note(62))};
    const auto result = player.processOffline(nrt, output.view().slice(2, 32), score);
    KEEL_CHECK_FALSE(result.error.isSet()); KEEL_CHECK_EQ(result.missingVoiceFrames, 0ull);
    for (uint32_t f = 0; f < 32; ++f) {
        float a = 0, b = 0;
        if (f >= 3 && f < 11) { a = 0.5f * static_cast<float>(std::min(f - 3, 4u)) / 4; }
        if (f >= 11 && f < 15) { a = 0.5f * static_cast<float>(15 - f) / 4; }
        if (f >= 7 && f < 20) { b = 0.25f * static_cast<float>(std::min(f - 7, 4u)) / 4; }
        for (uint32_t c = 0; c < 2; ++c) {
            const float expected = (f >= 3 ? signal(10 + (f - 3) % 5, c) * a : 0) + signal(4096, c) * b;
            KEEL_CHECK_EQ(output.view().at(c, f + 2), expected);
        }
    }
    KEEL_CHECK_EQ(player.activeVoices(), 0u);
    KEEL_CHECK(zero(output.view().slice(0, 2))); KEEL_CHECK(zero(output.view().slice(34, 2)));
    // Release during attack starts from the next sample's current gain, not full velocity.
    const events::Event early[] = {events::Event::makeNoteOn(0, note(62), 1), events::Event::makeNoteOff(2, note(62))};
    KEEL_CHECK_FALSE(player.processOffline(nrt, output.view(8), early).error.isSet());
    const float envelope[] = {0, 0.25f, 0.5f, 0.375f, 0.25f, 0.125f, 0, 0};
    for (uint32_t f = 0; f < 8; ++f) { KEEL_CHECK_EQ(output.view().at(0, f), signal(4096, 0) * envelope[f]); }
}

KEEL_TEST(sampler_offline_polyphony_matches_resident_across_block_plans) {
    base::NonRealtime nrt;
    Fixture file(nrt); KEEL_REQUIRE(file.written);
    auto clip = audiofile::decodeFile(nrt, file.name.c_str()); KEEL_REQUIRE(clip.ok());
    const sampler::Region regions[] = {{60, 0, 73, true, 1}, {61, 8000, 8021, true, 0.5f}, {62, 12000, 12007, false, 1}};
    const std::vector<events::Event> score = {events::Event::makeNoteOn(0, note(60, 1), 0.5f),
        events::Event::makeNoteOn(5, note(61, 2), 0.75f), events::Event::makeNoteOn(17, note(62, 3), 1),
        events::Event::makeNoteOn(45, note(60, 4), 0.25f), events::Event::makeNoteOff(58, note(60, 1)),
        events::Event::makeNoteChoke(91, note(61, 2)), events::Event::makeNoteOff(137, note(60, 4))};
    std::vector<float> reference;
    for (uint32_t block : {257u, 1u, 7u, 17u, 64u}) {
        sampler::StreamSampler player;
        KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), config(257), regions).ok());
        KEEL_CHECK(kFrames * 8ull > 10 * player.bufferBytes());
        const uint64_t bytes = player.bufferBytes();
        audio::Buffer<float> output(nrt, 2, 257);
        std::vector<float> rendered(257 * 2);
        size_t next = 0;
        for (uint32_t first = 0; first < 257;) {
            const uint32_t count = std::min(block, 257 - first);
            std::vector<events::Event> local;
            while (next < score.size() && score[next].frame < first + count) {
                auto event = score[next++]; event.frame -= first; local.push_back(event);
            }
            KEEL_CHECK_FALSE(player.processOffline(nrt, output.view(0)).error.isSet());
            const auto result = player.processOffline(nrt, output.view(count), local);
            KEEL_CHECK_FALSE(result.error.isSet()); KEEL_CHECK_EQ(result.missingVoiceFrames, 0ull);
            for (uint32_t f = 0; f < count; ++f) {
                for (uint32_t c = 0; c < 2; ++c) { rendered[(first + f) * 2 + c] = output.view().at(c, f); }
            }
            first += count;
        }
        KEEL_CHECK_EQ(player.bufferBytes(), bytes); KEEL_CHECK_EQ(player.activeVoices(), 0u);
        if (reference.empty()) { reference = rendered; }
        else { KEEL_CHECK(reference == rendered); }
    }
    // Independent resident score before voices are reused: no cache, cursor or sampler code.
    for (uint32_t f = 0; f < 45; ++f) {
        for (uint32_t c = 0; c < 2; ++c) {
            float expected = clip.value().samples.view().at(c, f % 73) * 0.5f;
            if (f >= 5) { expected += clip.value().samples.view().at(c, 8000 + (f - 5) % 21) * (0.75f * 0.5f); }
            if (f >= 17 && f < 24) { expected += clip.value().samples.view().at(c, 12000 + f - 17); }
            KEEL_CHECK_EQ(reference[f * 2 + c], expected);
        }
    }
}

KEEL_TEST(sampler_note_identity_stealing_retrigger_seek_and_drop) {
    base::NonRealtime nrt;
    Fixture file(nrt); KEEL_REQUIRE(file.written);
    sampler::StreamSampler player;
    auto cfg = config(); cfg.voices = 2;
    const sampler::Region regions[] = {{60, 0, 17, true, 1}, {61, 8000, 8031, true, 1}};
    KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg, regions).ok());
    audio::Buffer<float> output(nrt, 2, 8);
    const events::Event starts[] = {events::Event::makeNoteOn(0, note(60, 1), 1), events::Event::makeNoteOn(0, note(60, 2), 1),
        events::Event::makeNoteOn(0, note(61, 3), 1)};
    KEEL_CHECK_FALSE(player.processOffline(nrt, output.view(0), starts).error.isSet());
    KEEL_CHECK_EQ(player.activeVoices(), 2u); KEEL_CHECK_EQ(player.steals(), 1ull);
    KEEL_CHECK_EQ(player.voice(0).note.id, 3); KEEL_CHECK_EQ(player.voice(1).note.id, 2);
    KEEL_CHECK(player.seekVoice(0, 8029)); KEEL_CHECK_FALSE(player.seekVoice(0, 8031));
    KEEL_CHECK_FALSE(player.seekVoice(2, 0));
    KEEL_CHECK_FALSE(player.processOffline(nrt, output.view(4)).error.isSet());
    KEEL_CHECK_EQ(player.voice(0).sourceFrame, 8002ull);
    const events::Event retrigger = events::Event::makeNoteOn(0, note(60, 2), 0.5f);
    KEEL_CHECK_FALSE(player.processOffline(nrt, output.view(0), {&retrigger, 1}).error.isSet());
    KEEL_CHECK_EQ(player.voice(1).sourceFrame, 0ull); KEEL_CHECK_EQ(player.steals(), 1ull);
    const events::Event choke = events::Event::makeNoteChoke(0, note(99, 2)); // host id decides
    KEEL_CHECK_FALSE(player.process(output.view(0), {&choke, 1}).error.isSet());
    KEEL_CHECK_EQ(player.activeVoices(), 1u);
    player.reset(); KEEL_CHECK_EQ(player.activeVoices(), 0u); KEEL_CHECK_EQ(player.steals(), 0ull);
    cfg.stealOldest = false;
    KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg, regions).ok());
    KEEL_CHECK_FALSE(player.process(output.view(0), starts).error.isSet());
    KEEL_CHECK_EQ(player.droppedNotes(), 1ull); KEEL_CHECK_EQ(player.steals(), 0ull);
    const events::Event invalid[] = {events::Event::makeNoteOn(0, note(127), 1),
        events::Event::makeNoteOn(0, note(60), std::numeric_limits<float>::quiet_NaN())};
    KEEL_CHECK_FALSE(player.process(output.view(0), invalid).error.isSet());
    KEEL_CHECK_EQ(player.droppedNotes(), 3ull);
    const auto off = events::Event::makeNoteOff(0, {}); // wildcard releases all
    KEEL_CHECK_FALSE(player.process(output.view(0), {&off, 1}).error.isSet());
    KEEL_CHECK_EQ(player.activeVoices(), 0u);
}

KEEL_TEST(sampler_a_voice_whose_slot_is_taken_fades_and_the_new_note_starts_when_it_has) {
    // A note that takes a sounding slot - a steal, or the same note again - cut the voice there in one
    // sample: a click (the framework review of 2026-11-11). With Config::stealFadeFrames the voice fades
    // from the gain it has and the new note starts in the slot when the fade has ended, at a frame that
    // does not depend on how the block is cut. 0, the default, is the cut the sampler always made.
    base::NonRealtime nrt;
    Fixture file(nrt); KEEL_REQUIRE(file.written);
    // One voice and two one-frame loops, so each note is a constant times its envelope.
    const sampler::Region regions[] = {{60, 100, 101, true, 1}, {62, 4096, 4097, true, 1}};
    constexpr uint32_t kLength = 48;
    const auto render = [&](const sampler::Config& cfg, const std::vector<events::Event>& score, uint32_t block,
                            uint32_t* active = nullptr) {
        sampler::StreamSampler player;
        std::vector<float> rendered(kLength * 2, -99.0f);
        if (!player.prepare(nrt, file.name.c_str(), cfg, regions).ok()) {
            return rendered;
        }
        audio::Buffer<float> output(nrt, 2, kLength);
        size_t next = 0;
        for (uint32_t first = 0; first < kLength;) {
            const uint32_t count = std::min(block, kLength - first);
            std::vector<events::Event> local;
            while (next < score.size() && score[next].frame < first + count) {
                auto event = score[next++]; event.frame -= first; local.push_back(event);
            }
            if (player.processOffline(nrt, output.view(count), local).error.isSet()) {
                return std::vector<float>(kLength * 2, -98.0f);
            }
            for (uint32_t f = 0; f < count; ++f) {
                for (uint32_t c = 0; c < 2; ++c) { rendered[(first + f) * 2 + c] = output.view().at(c, f); }
            }
            first += count;
        }
        if (active != nullptr) { *active = player.activeVoices(); }
        return rendered;
    };
    // The largest move from one frame to the next where the slot changes hands (frames 10 to 18), channel 0.
    const auto step = [](const std::vector<float>& rendered) {
        float largest = 0;
        for (uint32_t f = 10; f <= 18; ++f) { largest = std::max(largest, std::abs(rendered[f * 2] - rendered[(f - 1) * 2])); }
        return largest;
    };
    auto cfg = config(64); cfg.voices = 1; cfg.attackFrames = 2; cfg.releaseFrames = 0; cfg.stealFadeFrames = 8;
    const float a0 = signal(100, 0), b0 = signal(4096, 0);
    // A at 0; B takes its slot at 10: A fades over frames 10 to 17 and B starts at 18.
    const std::vector<events::Event> steal = {events::Event::makeNoteOn(0, note(60, 1), 0.5f), events::Event::makeNoteOn(10, note(62, 2), 1.0f)};
    const std::vector<float> faded = render(cfg, steal, kLength);
    for (uint32_t f = 0; f < kLength; ++f) {
        for (uint32_t c = 0; c < 2; ++c) {
            float expected = 0;
            if (f < 10) { expected = signal(100, c) * (0.5f * 1.0f * (static_cast<float>(std::min(f, 2u)) / 2.0f)); }
            else if (f < 18) { expected = signal(100, c) * (0.5f * (static_cast<float>(8 - (f - 10)) / 8.0f)); }
            else { expected = signal(4096, c) * (1.0f * 1.0f * (static_cast<float>(std::min(f - 18, 2u)) / 2.0f)); }
            KEEL_CHECK_EQ(faded[f * 2 + c], expected);
        }
    }
    // The same score under every block plan: the fade crosses cuts, and the note starts inside a block,
    // on its first frame and on its last.
    for (const uint32_t block : {1u, 3u, 7u, 9u, 18u, 19u}) {
        KEEL_CHECK(render(cfg, steal, block) == faded);
    }
    // The cut, for what it was: the default has not changed.
    auto cut = cfg; cut.stealFadeFrames = 0;
    const std::vector<float> clicked = render(cut, steal, kLength);
    for (uint32_t f = 0; f < kLength; ++f) {
        const float expected = f < 10 ? a0 * (0.5f * 1.0f * (static_cast<float>(std::min(f, 2u)) / 2.0f))
                                      : b0 * (1.0f * 1.0f * (static_cast<float>(std::min(f - 10, 2u)) / 2.0f));
        KEEL_CHECK_EQ(clicked[f * 2], expected);
    }
    std::printf("  a stolen voice: the largest step from one frame to the next is %.4f cut and %.4f faded over 8 frames (the voice's level is %.4f, the new note's %.4f)\n",
                static_cast<double>(step(clicked)), static_cast<double>(step(faded)), static_cast<double>(std::abs(a0 * 0.5f)),
                static_cast<double>(std::abs(b0)));
    // (The new note has an attack of its own here, so the cut's step is the old voice's whole level.)
    KEEL_CHECK(step(clicked) >= std::abs(a0 * 0.5f) * 0.99f);
    KEEL_CHECK(step(faded) <= std::abs(a0 * 0.5f) / 8.0f * 1.01f);
    // The same note again fades and restarts likewise.
    const std::vector<events::Event> again = {events::Event::makeNoteOn(0, note(60, 1), 0.5f), events::Event::makeNoteOn(10, note(60, 1), 1.0f)};
    const std::vector<float> retriggered = render(cfg, again, kLength);
    for (uint32_t f = 0; f < kLength; ++f) {
        const float expected = f < 10 ? a0 * (0.5f * 1.0f * (static_cast<float>(std::min(f, 2u)) / 2.0f))
                             : f < 18 ? a0 * (0.5f * (static_cast<float>(8 - (f - 10)) / 8.0f))
                                      : a0 * (1.0f * 1.0f * (static_cast<float>(std::min(f - 18, 2u)) / 2.0f));
        KEEL_CHECK_EQ(retriggered[f * 2], expected);
    }
    // A note released before its turn never sounds: the fade runs out and the slot is free.
    uint32_t active = 99;
    const std::vector<events::Event> released = {events::Event::makeNoteOn(0, note(60, 1), 0.5f), events::Event::makeNoteOn(10, note(62, 2), 1.0f),
                                                 events::Event::makeNoteOff(12, note(62, 2))};
    for (const uint32_t block : {kLength, 5u}) {
        const std::vector<float> none = render(cfg, released, block, &active);
        for (uint32_t f = 0; f < kLength; ++f) {
            const float expected = f < 18 ? faded[f * 2] : 0.0f;
            KEEL_CHECK_EQ(none[f * 2], expected);
        }
        KEEL_CHECK_EQ(active, 0u);
    }
    // A newer note takes the place of one that was waiting.
    const std::vector<events::Event> replaced = {events::Event::makeNoteOn(0, note(60, 1), 0.5f), events::Event::makeNoteOn(10, note(62, 2), 1.0f),
                                                 events::Event::makeNoteOn(13, note(60, 3), 0.25f)};
    const std::vector<float> newer = render(cfg, replaced, kLength, &active);
    for (uint32_t f = 18; f < kLength; ++f) {
        KEEL_CHECK_EQ(newer[f * 2], a0 * (0.25f * 1.0f * (static_cast<float>(std::min(f - 18, 2u)) / 2.0f)));
    }
    KEEL_CHECK_EQ(active, 1u);
    // A voice already nearer its end than the fade keeps the release it has: released at 8 over 4
    // frames, taken at 10, it ends at 12 and the new note starts there.
    auto releasing = cfg; releasing.releaseFrames = 4;
    const std::vector<events::Event> ending = {events::Event::makeNoteOn(0, note(60, 1), 0.5f), events::Event::makeNoteOff(8, note(60, 1)),
                                               events::Event::makeNoteOn(10, note(62, 2), 1.0f)};
    const std::vector<float> ended = render(releasing, ending, kLength);
    for (uint32_t f = 0; f < kLength; ++f) {
        const float expected = f < 8 ? a0 * (0.5f * 1.0f * (static_cast<float>(std::min(f, 2u)) / 2.0f))
                             : f < 12 ? a0 * (0.5f * (static_cast<float>(4 - (f - 8)) / 4.0f))
                                      : b0 * (1.0f * 1.0f * (static_cast<float>(std::min(f - 12, 2u)) / 2.0f));
        KEEL_CHECK_EQ(ended[f * 2], expected);
    }
    // The ramps in seconds: 0.25 ms of attack at 48 kHz is 12 frames, and a quarter of a frame is one.
    auto timed = config(64); timed.voices = 1; timed.attackSeconds = 0.00025; timed.stealFadeSeconds = 0.000005;
    const std::vector<float> seconds = render(timed, steal, kLength);
    for (uint32_t f = 0; f < kLength; ++f) {
        const float expected = f < 10 ? a0 * (0.5f * 1.0f * (static_cast<float>(std::min(f, 12u)) / 12.0f))
                             : f < 11 ? a0 * ((0.5f * 1.0f * (10.0f / 12.0f)) * (1.0f / 1.0f))
                                      : b0 * (1.0f * 1.0f * (static_cast<float>(std::min(f - 11, 12u)) / 12.0f));
        KEEL_CHECK_EQ(seconds[f * 2], expected);
    }
    // A time that is not a time, or longer than the frame counts allow, is refused.
    sampler::StreamSampler refused;
    auto bad = config(64); bad.releaseSeconds = -1.0;
    KEEL_CHECK_FALSE(refused.prepare(nrt, file.name.c_str(), bad, regions).ok());
    bad = config(64); bad.attackSeconds = std::numeric_limits<double>::quiet_NaN();
    KEEL_CHECK_FALSE(refused.prepare(nrt, file.name.c_str(), bad, regions).ok());
    bad = config(64); bad.stealFadeSeconds = 400.0;
    KEEL_CHECK_FALSE(refused.prepare(nrt, file.name.c_str(), bad, regions).ok());
    bad = config(64); bad.stealFadeFrames = (1u << 24) + 1;
    KEEL_CHECK_FALSE(refused.prepare(nrt, file.name.c_str(), bad, regions).ok());
}

KEEL_TEST(sampler_live_prefetch_starvation_and_realtime_contract) {
    base::NonRealtime nrt;
    Fixture file(nrt); KEEL_REQUIRE(file.written);
    auto cfg = config(); cfg.cache.pages = 4; cfg.cache.reader.maxReadFrames = 64;
    const sampler::Region regions[] = {{60, 0, 17, true, 1}, {61, 128, 159, true, 1}};
    sampler::StreamSampler live, offline;
    KEEL_REQUIRE(live.prepare(nrt, file.name.c_str(), cfg, regions).ok());
    KEEL_REQUIRE(offline.prepare(nrt, file.name.c_str(), cfg, regions).ok());
    audio::Buffer<float> output(nrt, 2, 64), expected(nrt, 2, 64);
    const events::Event starts[] = {events::Event::makeNoteOn(0, note(60), 0.5f), events::Event::makeNoteOn(0, note(61), 0.75f)};
    auto result = live.process(output.view(8), starts);
    KEEL_CHECK_EQ(result.missingVoiceFrames, 16ull); KEEL_CHECK(zero(output.view(8)));
    KEEL_CHECK_EQ(live.voice(0).sourceFrame, 8ull); // starvation advances time
    live.reset();
    KEEL_CHECK_FALSE(live.process(output.view(0), starts).error.isSet());
    KEEL_REQUIRE(live.prefetch());
    (void)live.service(nrt, 4);
    KEEL_CHECK_FALSE(offline.processOffline(nrt, expected.view(), starts).error.isSet());
    KEEL_CHECK_REALTIME_SAFE("stream sampler process and controls", [&]() noexcept {
        result = live.process(output.view());
        (void)live.prefetch();
        (void)live.seekVoice(0, 3);
        (void)live.voice(0); (void)live.activeVoices(); (void)live.info();
        (void)live.droppedNotes(); (void)live.steals(); (void)live.bufferBytes();
        live.reset();
    });
    KEEL_CHECK_EQ(result.missingVoiceFrames, 0ull); KEEL_CHECK_FALSE(result.error.isSet());
    for (uint32_t c = 0; c < 2; ++c) {
        KEEL_CHECK(std::equal(output.view().channel(c).begin(), output.view().channel(c).end(), expected.view().channel(c).begin()));
    }
    KEEL_REQUIRE(live.prepare(nrt, file.name.c_str(), config(), regions).ok());
    KEEL_CHECK_FALSE(live.process(output.view(0), starts).error.isSet());
    KEEL_CHECK_FALSE(live.prefetch()); // one slot cannot hold two disjoint pending pages
}

KEEL_TEST(sampler_live_a_note_waiting_for_a_slot_has_its_first_block_prefetched) {
    // A note that waits for its slot to fade starts inside a later block, and prefetch() runs from the
    // voices' cursors: without a word for the note that waits, only the one page its note-on asked for
    // would be there when it starts. Here the slot is taken four frames before a block ends; the fade
    // crosses into the next block, where the new note plays 60 frames over four pages of 16.
    base::NonRealtime nrt;
    Fixture file(nrt); KEEL_REQUIRE(file.written);
    auto cfg = config(64); cfg.cache.pages = 8; cfg.cache.reader.maxReadFrames = 16; cfg.voices = 1; cfg.stealFadeFrames = 8;
    const sampler::Region regions[] = {{60, 0, 16, true, 1}, {61, 4096, 4296, false, 1}};
    sampler::StreamSampler live, offline;
    KEEL_REQUIRE(live.prepare(nrt, file.name.c_str(), cfg, regions).ok());
    KEEL_REQUIRE(offline.prepare(nrt, file.name.c_str(), cfg, regions).ok());
    audio::Buffer<float> output(nrt, 2, 64), expected(nrt, 2, 64);
    const events::Event first = events::Event::makeNoteOn(0, note(60, 1), 0.5f);
    const events::Event taken = events::Event::makeNoteOn(60, note(61, 2), 0.75f);
    KEEL_CHECK_FALSE(live.process(output.view(0), {&first, 1}).error.isSet());
    KEEL_REQUIRE(live.prefetch());
    (void)live.service(nrt, 8);
    auto result = live.process(output.view(), {&taken, 1});
    KEEL_CHECK_FALSE(result.error.isSet()); KEEL_CHECK_EQ(result.missingVoiceFrames, 0ull);
    KEEL_REQUIRE(live.prefetch()); // the fading voice's four frames, and the waiting note's first block
    (void)live.service(nrt, 8);
    result = live.process(output.view());
    KEEL_CHECK_FALSE(result.error.isSet());
    KEEL_CHECK_EQ(result.missingVoiceFrames, 0ull);
    std::printf("  the block a waiting note starts in: %llu frame(s) of it missing\n", static_cast<unsigned long long>(result.missingVoiceFrames));
    KEEL_CHECK_FALSE(offline.processOffline(nrt, expected.view(0), {&first, 1}).error.isSet());
    KEEL_CHECK_FALSE(offline.processOffline(nrt, expected.view(), {&taken, 1}).error.isSet());
    KEEL_CHECK_FALSE(offline.processOffline(nrt, expected.view()).error.isSet());
    for (uint32_t c = 0; c < 2; ++c) {
        KEEL_CHECK(std::equal(output.view().channel(c).begin(), output.view().channel(c).end(), expected.view().channel(c).begin()));
    }
    KEEL_CHECK_EQ(output.view().at(0, 4), signal(4096, 0) * 0.75f); // the note's first frame, four frames into the block
}

KEEL_TEST(sampler_live_loop_wrap_prefetches_the_resume_pages) {
    // prefetch() requests the pages a loop resumes on before the block that wraps (ADR-0032). The
    // loops in the test above wrap inside pages the main request already holds, so removing that
    // request failed nothing. Here the loop is 1000 frames against a 256-frame cache, so its first
    // pages are evicted before every wrap, and its begin is not page-aligned, so the block after a
    // wrap reads two pages. The 16-frame overlap is shorter than a page: its head request loads the
    // page at begin, not the next one, where playback resumes after begin + overlap. The pitched
    // passes size the resume request from the source the converter needs, not from the output block.
    //
    // The last pass shows the limit docs/STREAM_SAMPLER.md states. A wrap whose tail and resume
    // branch each cross a page needs four pages; with three, prefetch() accepts every request while
    // the least recently used page it replaces is one the next block reads.
    base::NonRealtime nrt;
    Fixture file(nrt); KEEL_REQUIRE(file.written);
    struct Pass { uint32_t overlap; bool pitched; uint32_t pages; };
    for (const auto [overlap, pitched, pages] : std::array<Pass, 5>{{{0, false, 4}, {16, false, 4},
             {0, true, 4}, {16, true, 4}, {0, false, 3}}}) {
        auto cfg = config();
        cfg.cache.pages = pages;
        cfg.cache.reader.maxReadFrames = 64;
        cfg.enableRateConversion = pitched;
        cfg.sampleRate = pitched ? 44100 : 48000;
        const sampler::Region region{60, 40, 1040, true, 1, 1, 1, overlap};
        sampler::StreamSampler live, offline;
        KEEL_REQUIRE(live.prepare(nrt, file.name.c_str(), cfg, {&region, 1}).ok());
        KEEL_REQUIRE(offline.prepare(nrt, file.name.c_str(), cfg, {&region, 1}).ok());
        audio::Buffer<float> output(nrt, 2, 64), expected(nrt, 2, 64);
        const auto on = events::Event::makeNoteOn(0, note(60), 1);
        KEEL_REQUIRE(!offline.processOffline(nrt, expected.view(0), {&on, 1}).error.isSet());
        KEEL_REQUIRE(!live.process(output.view(0), {&on, 1}).error.isSet());
        bool accepted = live.prefetch(); // start warm: a cold attack is a separate, documented miss
        (void)live.service(nrt, 4);
        uint64_t missing = 0;
        uint32_t wraps = 0, refused = 0, missedAfterAccepted = 0, differing = 0, errors = 0;
        for (uint32_t block = 0; block < 80; ++block) {
            const uint64_t before = live.voice(0).sourceFrame;
            const auto result = live.process(output.view());
            const auto reference = offline.processOffline(nrt, expected.view());
            errors += result.error.isSet() || reference.error.isSet() || reference.missingVoiceFrames != 0 ? 1u : 0u;
            missing += result.missingVoiceFrames;
            missedAfterAccepted += accepted && result.missingVoiceFrames != 0 ? 1u : 0u;
            wraps += live.voice(0).sourceFrame < before ? 1u : 0u;
            for (uint32_t c = 0; c < 2; ++c) {
                for (uint32_t f = 0; f < 64; ++f) { differing += output.view().at(c, f) != expected.view().at(c, f) ? 1u : 0u; }
            }
            accepted = live.prefetch(); // after process(), as a product's callback calls it
            refused += accepted ? 0u : 1u;
            (void)live.service(nrt, 4); // the worker, between callbacks
        }
        std::printf("  loop wrap, %s, overlap %u, %u pages: %u wraps in 80 blocks; missing voice frames %llu, "
                    "in %u block(s) after an accepted prefetch(); refused prefetches %u; samples differing "
                    "from processOffline %u\n", pitched ? "pitched 48k->44.1k" : "native", overlap, pages, wraps,
                    static_cast<unsigned long long>(missing), missedAfterAccepted, refused, differing);
        KEEL_CHECK_EQ(wraps, 5u); KEEL_CHECK_EQ(errors, 0u);
        if (pages == 4) {
            KEEL_CHECK_EQ(refused, 0u); KEEL_CHECK_EQ(missing, 0ull); KEEL_CHECK_EQ(differing, 0u);
        } else {
            KEEL_CHECK(missedAfterAccepted != 0);
        }
    }
}

KEEL_TEST(sampler_rejects_bad_calls_without_changing_voices_and_moves_safely) {
    base::NonRealtime nrt;
    Fixture file(nrt); KEEL_REQUIRE(file.written);
    sampler::StreamSampler player;
    auto cfg = config(); cfg.maxEvents = 2;
    KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg).ok());
    audio::Buffer<float> output(nrt, 2, 65);
    auto on = events::Event::makeNoteOn(0, note(60), 1);
    KEEL_CHECK_FALSE(player.processOffline(nrt, output.view(4), {&on, 1}).error.isSet());
    const auto before = player.voice(0);
    const events::Event unordered[] = {events::Event::makeNoteChoke(4, {}), events::Event::makeNoteOn(3, note(60), 1)};
    KEEL_CHECK(player.process(output.view(8), unordered).error.is(base::BaseError::InvalidArgument));
    KEEL_CHECK_EQ(player.voice(0).sourceFrame, before.sourceFrame); KEEL_CHECK(zero(output.view(8)));
    KEEL_CHECK(player.process(output.view()).error.is(base::BaseError::InvalidArgument));
    KEEL_CHECK_EQ(player.voice(0).sourceFrame, before.sourceFrame);
    on.frame = 9;
    KEEL_CHECK(player.process(output.view(8), {&on, 1}).error.is(base::BaseError::InvalidArgument));
    const std::array<events::Event, 3> tooMany{};
    KEEL_CHECK(player.process(output.view(8), tooMany).error.is(base::BaseError::InvalidArgument));
    KEEL_CHECK(player.process(output.view(8).channels(0, 1)).error.is(base::BaseError::InvalidArgument));
    auto badRate = cfg; badRate.sampleRate = 44100;
    KEEL_CHECK(player.prepare(nrt, file.name.c_str(), badRate).error().is(base::BaseError::Unsupported));
    sampler::Region duplicates[] = {{60, 0, 4}, {60, 8, 16}};
    KEEL_CHECK_FALSE(player.prepare(nrt, file.name.c_str(), cfg, duplicates).ok());
    for (const sampler::Region bad : {sampler::Region{60, 1, 1}, sampler::Region{60, 0, kFrames + 1},
                                      sampler::Region{128, 0, 0}, sampler::Region{60, 0, 0, false, -1}}) {
        KEEL_CHECK_FALSE(player.prepare(nrt, file.name.c_str(), cfg, {&bad, 1}).ok());
    }
    auto limited = cfg; limited.maxScratchBytes = 1;
    KEEL_CHECK(player.prepare(nrt, file.name.c_str(), limited).error().is(base::BaseError::Capacity));
    KEEL_CHECK_EQ(player.voice(0).sourceFrame, before.sourceFrame);
    sampler::StreamSampler moved(std::move(player));
    KEEL_CHECK_EQ(moved.voice(0).sourceFrame, before.sourceFrame);
    KEEL_CHECK(player.process(output.view(8)).error.is(base::BaseError::NotPrepared));
    // Boundary events apply after output; zero-frame calls can deliver immediate controls.
    moved.reset(); on.frame = 8;
    KEEL_CHECK_FALSE(moved.processOffline(nrt, output.view(8), {&on, 1}).error.isSet());
    KEEL_CHECK(zero(output.view(8))); KEEL_CHECK_EQ(moved.activeVoices(), 1u);
    KEEL_CHECK_FALSE(moved.processOffline(nrt, output.view(1)).error.isSet());
    KEEL_CHECK_EQ(output.view().at(0, 0), signal(0, 0));
}

KEEL_TEST(sampler_worker_and_audio_owner_survive_discontinuous_reads) {
    base::NonRealtime nrt;
    Fixture file(nrt); KEEL_REQUIRE(file.written);
    sampler::StreamSampler player;
    auto cfg = config(); cfg.cache.pages = 3;
    KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg).ok());
    audio::Buffer<float> output(nrt, 2, 1);
    const auto on = events::Event::makeNoteOn(0, note(60), 1);
    KEEL_CHECK_FALSE(player.process(output.view(0), {&on, 1}).error.isSet());
    std::atomic<bool> stop{false};
    std::thread worker([&] {
        base::NonRealtime workerToken;
        while (!stop.load(std::memory_order_relaxed)) { (void)player.service(workerToken, 3); std::this_thread::yield(); }
    });
    uint32_t hits = 0;
    bool valid = true;
    HitGuard guard(3000);
    while (guard.more(hits)) {
        const uint64_t first = (uint64_t{hits} * 619) % (kFrames - 1);
        valid = player.seekVoice(0, first) && valid;
        const auto result = player.process(output.view());
        valid = valid && !result.error.isSet();
        if (result.missingVoiceFrames == 0) {
            valid = valid && output.view().at(0, 0) == signal(first, 0) && output.view().at(1, 0) == signal(first, 1);
            ++hits;
        } else { valid = valid && zero(output.view()); std::this_thread::yield(); }
    }
    stop.store(true, std::memory_order_relaxed); worker.join();
    guard.report("discontinuous reads", hits);
    KEEL_CHECK(valid);
    KEEL_CHECK(!guard.hung());
    KEEL_CHECK(guard.enough(hits));
}

KEEL_TEST(sampler_offline_errors_and_quiescent_asset_replacement) {
    base::NonRealtime nrt;
    Fixture broken(nrt), replacement(nrt); KEEL_REQUIRE(broken.written && replacement.written);
    sampler::StreamSampler player;
    const sampler::Region region{60, 16000, 16100, false, 1};
    KEEL_REQUIRE(player.prepare(nrt, broken.name.c_str(), config(), {&region, 1}).ok());
    // A file should remain immutable, but a detected short read must still be safe and visible.
    std::error_code error;
    std::filesystem::resize_file(broken.path, 44, error); KEEL_REQUIRE(!error);
    audio::Buffer<float> output(nrt, 2, 8);
    const auto on = events::Event::makeNoteOn(0, note(60), 1);
    const auto failed = player.processOffline(nrt, output.view(), {&on, 1});
    KEEL_CHECK(failed.error.is(base::BaseError::Io)); KEEL_CHECK_EQ(failed.missingVoiceFrames, 8ull);
    KEEL_CHECK(zero(output.view())); KEEL_CHECK_EQ(player.voice(0).sourceFrame, 16008ull);
    player.reset(); KEEL_CHECK_EQ(player.activeVoices(), 0u);
    KEEL_REQUIRE(player.prepare(nrt, replacement.name.c_str(), config()).ok());
    KEEL_CHECK_EQ(player.activeVoices(), 0u); KEEL_CHECK_EQ(player.droppedNotes(), 0ull);
    const auto restored = player.processOffline(nrt, output.view(), {&on, 1});
    KEEL_CHECK_FALSE(restored.error.isSet()); KEEL_CHECK_EQ(restored.missingVoiceFrames, 0ull);
    for (uint32_t f = 0; f < 8; ++f) { KEEL_CHECK_EQ(output.view().at(0, f), signal(f, 0)); }
}

namespace {
// Test-only model: existing stereo test buses/parameter table, replacing gain DSP with sampling.
// File loading is configure-only; the host callback remains realtime even for offline host flags.
class StreamingModel : public processor::testing::GainModel {
public:
    explicit StreamingModel(std::string path) : path_(std::move(path)) {}
    base::Status configure(const processor::Configure& configuration) {
        auto cfg = config(configuration.maxFrames);
        cfg.sampleRate = configuration.sampleRate;
        cfg.cache.pages = 4;
        cfg.cache.reader.maxReadFrames = 64;
        const sampler::Region region{60, 0, 73, true, 1};
        return player.prepare(*configuration.nrt, path_.c_str(), cfg, {&region, 1});
    }
    void reset() noexcept { player.reset(); }
    processor::ProcessStatus process(processor::Block& block) noexcept {
        const auto input = block.eventsIn ? block.eventsIn->events() : std::span<const events::Event>{};
        const auto result = player.process(block.outputs[0].audio, input);
        (void)player.prefetch();
        return result.error.isSet() ? processor::ProcessStatus::Error : processor::ProcessStatus::Continue;
    }
    sampler::StreamSampler player;
private:
    std::string path_;
};
} // namespace

KEEL_TEST(sampler_runs_inside_processor_instance_without_callback_io) {
    base::NonRealtime nrt;
    Fixture file(nrt); KEEL_REQUIRE(file.written);
    processor::HostLink link;
    processor::testing::Host host(nrt, processor::Instance::create<StreamingModel>(nrt, link, file.name), 16);
    KEEL_REQUIRE(host.configure(48000, 64).ok());
    auto& model = *host.instance().modelAs<StreamingModel>();
    KEEL_REQUIRE(host.eventsIn().push(events::Event::makeNoteOn(0, note(60), 1)));
    KEEL_CHECK(host.process(1, 0) != processor::ProcessStatus::Error); // cold page: silence, cursor advances
    (void)model.player.service(nrt, 4); // product's non-realtime servicing point
    host.eventsIn().clear();
    processor::ProcessStatus status{};
    KEEL_CHECK_REALTIME_SAFE("sampler through Instance", [&]() noexcept { status = host.process(64, 1); });
    KEEL_CHECK(status != processor::ProcessStatus::Error);
    for (uint32_t c = 0; c < 2; ++c) {
        for (uint32_t f = 0; f < 64; ++f) { KEEL_CHECK_EQ(host.output().at(c, f), signal(f + 1, c)); }
    }
}
