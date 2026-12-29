// The poly synth: notes sound and release, polyphony and stealing, unison, per-note expression
// reaching one voice, bit-identical output across block plans (a dense block of note traffic and
// a block of more than 1024 events among them), the voice batch kernels held to
// the scalar voice lane by lane and the batched product to the scalar one, the matrix in the
// state, the render registry and realtime safety; and chunk jobs that do not complete
// (docs/MULTICORE.md section 4): a task stopped just after its check while the next block runs,
// a job held over blocks and taken back, the voices that missed frames, a reset meanwhile.

#include <keel/base/clock.hpp>
#include <keel/dsp/filters.hpp>
#include <keel/dsp/oscillator.hpp>
#include <keel/examples/detail/voice_kernels.hpp>
#include <keel/examples/poly_synth.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/simd/dispatch.hpp>
#include <keel/render/registry.hpp>
#include <keel/rt/scope.hpp>
#include <keel/rt/testing/controlled_worker.hpp>
#include <keel/rt/worker_pool.hpp>
#include <keel/state/tree.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

using namespace keel;
using keel::examples::PolySynth;

namespace {

/// A deadline no scheduler delay reaches, for a test whose subject is results rather than timing:
/// the audio thread's budget and the workers' barrier both get it, since either one passing
/// abandons a block (docs/TESTING.md, executor suites under load).
constexpr std::uint64_t kNoSchedulerDelayReaches = 60'000'000'000;

struct Link final : processor::HostLink {};

events::NoteId note(std::int16_t key, std::int16_t channel = 0, std::int32_t id = -1) {
    events::NoteId n;
    n.id = id;
    n.port = 0;
    n.channel = channel;
    n.key = key;
    return n;
}

struct Rig {
    const base::NonRealtime nrt;
    Link link;
    processor::testing::Host host;
    base::SamplePosition position = 0;

    bool configured = false;

    /// 1024 events per block is what the VST3 and CLAP adapters carry.
    explicit Rig(base::Frames maxFrames = 512, std::uint32_t eventCapacity = 1024)
        : host(nrt, processor::Instance::create<PolySynth>(nrt, link), eventCapacity) {
        configured = host.configure(48000.0, maxFrames).ok();
    }
    PolySynth& synth() { return *host.instance().modelAs<PolySynth>(); }

    /// Renders `frames` and returns the block's RMS over both channels.
    float render(base::Frames frames) {
        static_cast<void>(host.process(frames, position));
        position += frames;
        double sum = 0.0;
        for (std::uint32_t c = 0; c < 2; ++c) {
            for (base::Frames f = 0; f < frames; ++f) {
                const float s = host.output().at(c, f);
                sum += static_cast<double>(s) * static_cast<double>(s);
            }
        }
        return static_cast<float>(std::sqrt(sum / (2.0 * frames)));
    }
};

struct Timed {
    base::SamplePosition position;
    events::Event event;
};

/// Renders `score` (in position order) from the rig's position up to `total` in blocks of
/// `blockFrames` and returns the output, left and right interleaved. `pushed` turns false when
/// the host's stream refuses an event.
std::vector<float> renderInBlocks(Rig& rig, const std::vector<Timed>& score, base::Frames blockFrames,
                                  base::SamplePosition total, bool& pushed) {
    std::vector<float> out;
    std::size_t next = 0;
    while (rig.position < total) {
        const auto frames = static_cast<base::Frames>(std::min<base::SamplePosition>(blockFrames, total - rig.position));
        while (next < score.size() && score[next].position < rig.position + static_cast<base::SamplePosition>(frames)) {
            events::Event e = score[next].event;
            e.frame = static_cast<base::Frames>(score[next].position - rig.position);
            pushed = rig.host.eventsIn().push(e) && pushed;
            ++next;
        }
        static_cast<void>(rig.host.process(frames, rig.position));
        for (base::Frames f = 0; f < frames; ++f) {
            out.push_back(rig.host.output().at(0, f));
            out.push_back(rig.host.output().at(1, f));
        }
        rig.position += frames;
    }
    return out;
}

/// How many samples differ, and the frame of the first that does (the size when none).
struct Difference {
    std::size_t samples = 0;
    std::size_t firstFrame = 0;
};

Difference compareRenders(const std::vector<float>& a, const std::vector<float>& b) {
    Difference d;
    d.firstFrame = a.size() / 2;
    for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
        if (a[i] != b[i]) {
            d.firstFrame = std::min(d.firstFrame, i / 2);
            ++d.samples;
        }
    }
    return d;
}

} // namespace

KEEL_TEST(poly_synth_notes_sound_and_release) {
    Rig rig;
    KEEL_REQUIRE(rig.configured);
    KEEL_CHECK_NEAR(rig.render(512), 0.0f, 1e-9f); // silence before any note
    KEEL_CHECK(rig.host.eventsIn().push(events::Event::makeNoteOn(64, note(60), 0.9f)));
    const float attack = rig.render(512);
    KEEL_CHECK(attack > 1e-4f);
    KEEL_CHECK_EQ(rig.synth().pool().activeCount(), 1u);
    float sustain = 0.0f;
    for (int i = 0; i < 20; ++i) {
        sustain = rig.render(512);
    }
    KEEL_CHECK(sustain > 0.01f);
    processor::VoiceInfo info;
    KEEL_REQUIRE(rig.host.instance().feeds().voices.read(info));
    KEEL_CHECK_EQ(info.active, 1u);
    KEEL_CHECK_EQ(info.capacity, PolySynth::kVoices);
    KEEL_CHECK_EQ(info.eventsLandedEarly, std::uint64_t{0});
    processor::MeterSample meter;
    KEEL_REQUIRE(rig.host.instance().feeds().meters.read(meter));
    KEEL_CHECK(meter.peak[0] > 0.0f);
    KEEL_CHECK(rig.host.eventsIn().push(events::Event::makeNoteOff(0, note(60), 0.5f)));
    float tail = 1.0f;
    for (int i = 0; i < 60 && rig.synth().pool().activeCount() > 0; ++i) {
        tail = rig.render(512);
    }
    KEEL_CHECK_EQ(rig.synth().pool().activeCount(), 0u); // the release ended and the voice was freed
    KEEL_CHECK_NEAR(rig.render(512), 0.0f, 1e-9f);
    KEEL_CHECK(tail < sustain);
}

KEEL_TEST(poly_synth_polyphony_stealing_and_unison) {
    Rig rig;
    for (std::int16_t k = 0; k < 40; ++k) {
        KEEL_CHECK(rig.host.eventsIn().push(events::Event::makeNoteOn(static_cast<base::Frames>(k), note(static_cast<std::int16_t>(36 + k)), 0.7f)));
    }
    static_cast<void>(rig.render(512));
    KEEL_CHECK_EQ(rig.synth().pool().activeCount(), PolySynth::kVoices);
    KEEL_CHECK_EQ(rig.synth().pool().steals(), std::uint64_t{8});
    KEEL_CHECK_EQ(rig.synth().pool().notesStarted(), std::uint64_t{40});
    rig.synth().reset();
    KEEL_CHECK_EQ(rig.synth().pool().activeCount(), 0u);
    // Unison from the parameter: one note takes three voices.
    const std::uint32_t unison = PolySynth::table().indexOf(PolySynth::kUnisonId).value_or(0);
    rig.host.instance().bridge().set(unison, 3.0f);
    static_cast<void>(rig.render(512)); // the tick reads the new unison count
    KEEL_CHECK(rig.host.eventsIn().push(events::Event::makeNoteOn(0, note(60), 0.7f)));
    static_cast<void>(rig.render(512));
    KEEL_CHECK_EQ(rig.synth().pool().activeCount(), 3u);
    KEEL_CHECK(rig.synth().pool().voice(0).detuneSemitones < 0.0f);
    KEEL_CHECK(rig.synth().pool().voice(2).detuneSemitones > 0.0f);
    KEEL_CHECK(rig.host.eventsIn().push(events::Event::makeNoteOff(0, note(60), 0.5f)));
    static_cast<void>(rig.render(512));
    KEEL_CHECK_EQ(rig.synth().pool().allocator().heldCount(), 0u);
}

KEEL_TEST(poly_synth_output_does_not_depend_on_the_block_plan) {
    // The same score rendered in 512-frame blocks and in an uneven plan must be bit-identical.
    struct Score {
        base::SamplePosition position;
        events::Event event;
    };
    std::vector<Score> score;
    score.push_back({100, events::Event::makeNoteOn(0, note(60, 0, 1), 0.8f)});
    score.push_back({130, events::Event::makeNoteOn(0, note(67, 0, 2), 0.6f)});
    score.push_back({700, events::Event::makeExpression(0, note(-1, -1, 2), events::ExpressionKind::Tuning, 1.5)});
    score.push_back({900, events::Event::makeNoteOff(0, note(60, 0, 1), 0.5f)});
    score.push_back({1500, events::Event::makeNoteOn(0, note(72, 0, 3), 0.9f)});
    score.push_back({1517, events::Event::makeNoteOff(0, note(72, 0, 3), 0.5f)}); // shorter than a block
    score.push_back({2400, events::Event::makeNoteOff(0, note(67, 0, 2), 0.5f)});
    score.push_back({2600, events::Event::makeMidi1(0, 0xB0, 1, 100, 3, 0)});
    const std::vector<base::Frames> plans[2] = {{512, 512, 512, 512, 512, 512, 512, 512},
                                                {37, 475, 1, 511, 128, 384, 300, 212, 512, 500, 12, 1024}};
    std::vector<float> renders[2];
    for (int variant = 0; variant < 2; ++variant) {
        Rig rig(1024);
        std::size_t next = 0;
        for (const base::Frames frames : plans[variant]) {
            while (next < score.size() && score[next].position < rig.position + static_cast<base::SamplePosition>(frames)) {
                events::Event e = score[next].event;
                e.frame = static_cast<base::Frames>(score[next].position - rig.position);
                KEEL_REQUIRE(rig.host.eventsIn().push(e));
                ++next;
            }
            static_cast<void>(rig.host.process(frames, rig.position));
            for (base::Frames f = 0; f < frames; ++f) {
                renders[variant].push_back(rig.host.output().at(0, f));
                renders[variant].push_back(rig.host.output().at(1, f));
            }
            rig.position += frames;
        }
    }
    KEEL_REQUIRE_EQ(renders[0].size(), renders[1].size());
    std::size_t mismatches = 0;
    std::size_t firstMismatch = renders[0].size();
    float energy = 0.0f;
    for (std::size_t i = 0; i < renders[0].size(); ++i) {
        if (renders[0][i] != renders[1][i]) {
            firstMismatch = std::min(firstMismatch, i);
            ++mismatches;
        }
        energy += renders[0][i] * renders[0][i];
    }
    KEEL_CHECK_EQ(mismatches, std::size_t{0});
    KEEL_CHECK_EQ(firstMismatch / 2, renders[0].size() / 2); // the frame of the first mismatch
    KEEL_CHECK(energy > 1.0f);
}

KEEL_TEST(poly_synth_publishes_the_note_events_its_queue_landed_early) {
    // Backlog row 74: voices::Pool counts the events a full queue lands before their tick (RS-13), and
    // the voices feed carries the count, so an editor can show that a host's blocks brought more than
    // the queue holds. A block of what the adapters carry never fills the 2048-event queue (the test
    // above), so this one stacks blocks shorter than a control interval into one tick cell, as a host
    // with tiny blocks can: 1000 events at each of frames 1, 2 and 3, after tick 0 and before tick 32.
    // The queue lands its oldest entry for each arrival past its capacity: 3000 - 2048 = 952.
    Rig rig(512);
    KEEL_REQUIRE(rig.configured);
    static_cast<void>(rig.render(1)); // tick 0, nothing queued
    std::int32_t id = 1;
    for (int block = 0; block < 3; ++block) {
        for (int pair = 0; pair < 500; ++pair, ++id) {
            const auto key = static_cast<std::int16_t>(36 + id % 48);
            KEEL_REQUIRE(rig.host.eventsIn().push(events::Event::makeNoteOn(0, note(key, 0, id), 0.7f)));
            KEEL_REQUIRE(rig.host.eventsIn().push(events::Event::makeNoteOff(0, note(key, 0, id), 0.5f)));
        }
        static_cast<void>(rig.render(1));
    }
    processor::VoiceInfo info;
    KEEL_REQUIRE(rig.host.instance().feeds().voices.read(info));
    const std::uint64_t pool = rig.synth().pool().eventsLandedEarly();
    const std::uint64_t expected = 3u * 1000u - voices::Pool::kPendingEvents;
    std::printf("    3000 note events in one tick cell, queue %u: the pool landed %llu early, the feed says %llu (expected %llu)\n",
                voices::Pool::kPendingEvents, static_cast<unsigned long long>(pool),
                static_cast<unsigned long long>(info.eventsLandedEarly), static_cast<unsigned long long>(expected));
    KEEL_CHECK_EQ(pool, expected);
    KEEL_CHECK_EQ(info.eventsLandedEarly, pool);
    // The tick lands the rest on time; the count stays what it was, and the feed with it.
    static_cast<void>(rig.render(64));
    KEEL_REQUIRE(rig.host.instance().feeds().voices.read(info));
    KEEL_CHECK_EQ(info.eventsLandedEarly, expected);
}

KEEL_TEST(poly_synth_a_dense_block_renders_what_32_frame_blocks_render) {
    // 500 overlapping notes with host ids in the first 4096 frames, one every 8 frames and each
    // released 36 frames after it starts: 1000 events, within the 1024 a VST3 or CLAP block
    // carries. Rendered in 4096-frame blocks, the pool queues all 1000 before the block's first
    // tick; in 32-frame blocks it never holds more than a few. The renders must be bit-identical
    // and leave no voice held. A pool queue too small for one block lands the overflow before its
    // ticks, and a note off that lands ahead of its own queued note on holds that voice for good.
    std::vector<Timed> score;
    for (std::int32_t k = 0; k < 500; ++k) {
        const auto key = static_cast<std::int16_t>(36 + k % 48);
        score.push_back({8 * k, events::Event::makeNoteOn(0, note(key, 0, k + 1), 0.7f)});
        score.push_back({8 * k + 36, events::Event::makeNoteOff(0, note(key, 0, k + 1), 0.5f)});
    }
    std::stable_sort(score.begin(), score.end(), [](const Timed& a, const Timed& b) { return a.position < b.position; });
    constexpr base::SamplePosition kTotal = 6 * 4096; // the last release (0.3 s) ends well inside
    struct Outcome {
        std::vector<float> samples;
        std::uint32_t held = 0;
        std::uint32_t active = 0;
        std::uint64_t steals = 0;
        std::uint64_t landedEarly = 0;
        std::uint32_t streamCapacity = 0;
        bool configured = false;
        bool pushed = true;
    };
    auto render = [&](base::Frames blockFrames) {
        Outcome o;
        Rig rig(4096);
        o.configured = rig.configured;
        o.streamCapacity = rig.host.eventsIn().capacity();
        o.samples = renderInBlocks(rig, score, blockFrames, kTotal, o.pushed);
        o.held = rig.synth().pool().allocator().heldCount();
        o.active = rig.synth().pool().activeCount();
        o.steals = rig.synth().pool().steals();
        o.landedEarly = rig.synth().pool().eventsLandedEarly();
        return o;
    };
    const Outcome big = render(4096);
    const Outcome small = render(32);
    KEEL_REQUIRE(big.configured && small.configured);
    KEEL_REQUIRE(big.pushed && small.pushed); // the host's stream took every event
    KEEL_REQUIRE_EQ(big.samples.size(), small.samples.size());
    const Difference d = compareRenders(big.samples, small.samples);
    float energy = 0.0f;
    for (const float s : small.samples) {
        energy += s * s;
    }
    std::printf("dense block: %zu events in one 4096-frame block (stream capacity %u, pool queue %u): landed early %llu, "
                "held at the end %u (32-frame blocks %u), active %u (%u), steals %llu (%llu), %zu of %zu samples differ "
                "from 32-frame blocks, the first at frame %zu\n",
                score.size(), big.streamCapacity, voices::Pool::kPendingEvents, static_cast<unsigned long long>(big.landedEarly),
                big.held, small.held, big.active, small.active, static_cast<unsigned long long>(big.steals),
                static_cast<unsigned long long>(small.steals), d.samples, big.samples.size(), d.firstFrame);
    KEEL_CHECK_EQ(big.streamCapacity, 1024u);
    KEEL_CHECK_EQ(big.landedEarly, std::uint64_t{0}); // the queue holds a block of what the adapters carry
    KEEL_CHECK_EQ(big.held, 0u);
    KEEL_CHECK_EQ(small.held, 0u);
    KEEL_CHECK_EQ(big.active, 0u); // every release ended and freed its voice
    KEEL_CHECK_EQ(d.samples, std::size_t{0});
    KEEL_CHECK_EQ(big.steals, small.steals);
    KEEL_CHECK(small.steals > 0); // dense enough that voices are taken back
    KEEL_CHECK(energy > 1.0f);
}

KEEL_TEST(poly_synth_renders_every_frame_of_a_block_carrying_more_than_1024_events) {
    // A stream larger than the adapters' 1024 (the offline renderer's holds the whole timeline)
    // brings more than 1024 events in one block, and every event frame cuts a segment. One held
    // note and 1500 polyphonic key-pressure messages at frames 1..1500 (the synth ignores the
    // message, which only cuts segments), rendered in 4096-frame and in 32-frame blocks. A segment
    // table sized for 1024 events stops listing segments part-way through the big block, and the
    // frames after that render as silence.
    std::vector<Timed> score;
    score.push_back({0, events::Event::makeNoteOn(0, note(60, 0, 1), 0.8f)});
    for (std::int32_t f = 1; f <= 1500; ++f) {
        score.push_back({f, events::Event::makeMidi1(0, 0xA0, 60, static_cast<std::uint8_t>(f & 0x7F), 3, 0)});
    }
    constexpr base::SamplePosition kTotal = 2 * 4096;
    bool configured = true;
    bool pushed = true;
    std::uint32_t streamCapacity = 0;
    auto render = [&](base::Frames blockFrames) {
        Rig rig(4096, 2048);
        configured = configured && rig.configured;
        streamCapacity = rig.host.eventsIn().capacity();
        return renderInBlocks(rig, score, blockFrames, kTotal, pushed);
    };
    const std::vector<float> big = render(4096);
    const std::vector<float> small = render(32);
    KEEL_REQUIRE(configured && pushed);
    KEEL_REQUIRE_EQ(big.size(), small.size());
    std::uint32_t silentFrames = 0; // after the attack's first two ticks, in the big block
    for (std::size_t f = 64; f < 4096; ++f) {
        silentFrames += (big[2 * f] == 0.0f && big[2 * f + 1] == 0.0f) ? 1u : 0u;
    }
    const Difference d = compareRenders(big, small);
    std::printf("%zu events in one 4096-frame block (stream capacity %u): %u silent frames of 4032 after the attack, %zu of "
                "%zu samples differ from 32-frame blocks, the first at frame %zu\n",
                score.size(), streamCapacity, silentFrames, d.samples, big.size(), d.firstFrame);
    KEEL_CHECK_EQ(silentFrames, 0u);
    KEEL_CHECK_EQ(d.samples, std::size_t{0});
}

KEEL_TEST(poly_synth_voice_lanes_follow_the_scalar_voice_bit_for_bit) {
    // One lane sounding at a time (the others add exact zeros to the mix), so every lane of every
    // kernel on every compiled target can be held to the scalar oscillator and filter bit for
    // bit, the phase and the filter state it writes back included.
    using keel::examples::detail::VoiceBatch;
    constexpr std::uint32_t kFrames = 300;
    std::uint32_t targetsChecked = 0;
    for (const simd::Target target : {simd::Target::Baseline, simd::Target::Avx2}) {
        if (!simd::isTargetCompiled(target) || !simd::isTargetSupported(target)) {
            continue;
        }
        ++targetsChecked;
        const keel::examples::detail::VoiceKernels& kernels = keel::examples::detail::voiceKernels(target);
        for (int w = 0; w < 4; ++w) {
            for (int lane = 0; lane < VoiceBatch::kLanes; ++lane) {
                VoiceBatch batch{};
                batch.oscillator.waveform = static_cast<dsp::Waveform>(w);
                batch.oscillator.setPulseWidth(0.3f);
                for (int l = 0; l < VoiceBatch::kLanes; ++l) {
                    batch.oscillator.set(l, 110.0 * std::exp2(l / 3.0) + 0.37 * l, 48000.0);
                    batch.oscillator.reset(l, 0.11 * l);
                    batch.filter.set(l, 800.0 + 300.0 * l, 0.7 + 0.1 * l, 48000.0);
                    batch.filter.reset(l);
                }
                batch.left[lane] = 1.0f;
                batch.right[lane] = 0.5f;
                dsp::PolyBlepOscillator oscillator;
                oscillator.setWaveform(static_cast<dsp::Waveform>(w));
                oscillator.setPulseWidth(0.3f);
                oscillator.set(110.0 * std::exp2(lane / 3.0) + 0.37 * lane, 48000.0);
                oscillator.reset(0.11 * lane);
                dsp::Svf filter;
                filter.set(800.0 + 300.0 * lane, 0.7 + 0.1 * lane, 48000.0);
                std::vector<float> mixL(kFrames, 0.0f);
                std::vector<float> mixR(kFrames, 0.0f);
                kernels.render[w](batch, mixL.data(), mixR.data(), 0, kFrames);
                std::uint32_t mismatches = 0;
                float energy = 0.0f;
                for (std::uint32_t f = 0; f < kFrames; ++f) {
                    const float lp = filter.tick(oscillator.tick()).lp;
                    mismatches += (mixL[f] != lp * 1.0f || mixR[f] != lp * 0.5f) ? 1u : 0u;
                    energy += lp * lp;
                }
                if (mismatches != 0) {
                    std::printf("%s waveform %d lane %d: %u of %u frames differ\n", kernels.name, w, lane, mismatches, kFrames);
                }
                KEEL_CHECK_EQ(mismatches, 0u);
                KEEL_CHECK(energy > 1.0f);
                KEEL_CHECK_EQ(batch.oscillator.phase[lane], oscillator.phase());
                KEEL_CHECK_EQ(batch.filter.ic1[lane], filter.state().ic1eq);
                KEEL_CHECK_EQ(batch.filter.ic2[lane], filter.state().ic2eq);
            }
        }
    }
    KEEL_CHECK(targetsChecked >= 1);
}

KEEL_TEST(poly_synth_batched_voices_agree_with_the_scalar_voices) {
    // A score rendered by the batched voices on every compiled target and by the scalar voices:
    // the same samples to rounding (a chunk's lanes are summed in the target's horizontal order,
    // the scalar loop in voice order), with the batched edition the default.
    struct Score {
        base::SamplePosition position;
        events::Event event;
    };
    std::vector<Score> score;
    score.push_back({100, events::Event::makeNoteOn(0, note(60, 0, 1), 0.8f)});
    score.push_back({130, events::Event::makeNoteOn(0, note(67, 0, 2), 0.6f)});
    score.push_back({700, events::Event::makeExpression(0, note(-1, -1, 2), events::ExpressionKind::Tuning, 1.5)});
    score.push_back({900, events::Event::makeNoteOff(0, note(60, 0, 1), 0.5f)});
    score.push_back({1500, events::Event::makeNoteOn(0, note(72, 0, 3), 0.9f)});
    score.push_back({1517, events::Event::makeNoteOff(0, note(72, 0, 3), 0.5f)});
    score.push_back({2400, events::Event::makeNoteOff(0, note(67, 0, 2), 0.5f)});
    score.push_back({2600, events::Event::makeMidi1(0, 0xB0, 1, 100, 3, 0)});
    for (std::int16_t k = 0; k < 12; ++k) { // a chord that fills more than one chunk
        score.push_back({3000, events::Event::makeNoteOn(0, note(static_cast<std::int16_t>(48 + k), 0, 10 + k), 0.7f)});
    }
    bool rigsConfigured = true; // side effects stay out of the assertion macros, which Release compiles out
    bool eventsPushed = true;
    auto renderScore = [&](bool batched) {
        Rig rig(512);
        rigsConfigured = rigsConfigured && rig.configured;
        rig.synth().setBatching(batched);
        rig.synth().reset();
        KEEL_CHECK_EQ(rig.synth().batching(), batched);
        std::vector<float> out;
        std::size_t next = 0;
        for (int block = 0; block < 10; ++block) {
            while (next < score.size() && score[next].position < rig.position + 512) {
                events::Event e = score[next].event;
                e.frame = static_cast<base::Frames>(score[next].position - rig.position);
                eventsPushed = eventsPushed && rig.host.eventsIn().push(e);
                ++next;
            }
            static_cast<void>(rig.host.process(512, rig.position));
            for (base::Frames f = 0; f < 512; ++f) {
                out.push_back(rig.host.output().at(0, f));
                out.push_back(rig.host.output().at(1, f));
            }
            rig.position += 512;
        }
        return out;
    };
    const std::vector<float> scalar = renderScore(false);
    KEEL_REQUIRE(rigsConfigured && eventsPushed);
    float energy = 0.0f;
    for (const float s : scalar) {
        energy += s * s;
    }
    KEEL_CHECK(energy > 1.0f);
    for (const simd::Target target : {simd::Target::Baseline, simd::Target::Avx2}) {
        if (!simd::isTargetCompiled(target) || !simd::isTargetSupported(target)) {
            continue;
        }
        simd::overrideTarget(target);
        const std::vector<float> batched = renderScore(true);
        simd::clearTargetOverride();
        KEEL_REQUIRE_EQ(batched.size(), scalar.size());
        float maxDifference = 0.0f;
        for (std::size_t i = 0; i < scalar.size(); ++i) {
            maxDifference = std::max(maxDifference, std::fabs(batched[i] - scalar[i]));
        }
        std::printf("batched voices (%s) against scalar: max difference %.3g\n", simd::targetName(target), static_cast<double>(maxDifference));
        KEEL_CHECK(maxDifference <= 2.0e-5f);
    }
}

KEEL_TEST(poly_synth_expression_addresses_one_voice) {
    Rig rig;
    KEEL_CHECK(rig.host.eventsIn().push(events::Event::makeNoteOn(0, note(60, 1, 10), 0.8f)));
    KEEL_CHECK(rig.host.eventsIn().push(events::Event::makeNoteOn(0, note(64, 2, 11), 0.8f)));
    static_cast<void>(rig.render(512));
    KEEL_CHECK(rig.host.eventsIn().push(events::Event::makeExpression(0, note(-1, -1, 11), events::ExpressionKind::Tuning, 12.0)));
    KEEL_CHECK(rig.host.eventsIn().push(events::Event::makeExpression(0, note(-1, 1, -1), events::ExpressionKind::Pressure, 0.5)));
    KEEL_CHECK_EQ(rig.synth().pool().pendingEvents(), 0u);
    static_cast<void>(rig.render(512)); // both land at tick 16, the first tick of the block
    const voices::Pool& pool = rig.synth().pool();
    KEEL_CHECK_NEAR(pool.slot(0).expression[static_cast<int>(events::ExpressionKind::Tuning)], 0.0f, 1e-6f);
    KEEL_CHECK_NEAR(pool.slot(1).expression[static_cast<int>(events::ExpressionKind::Tuning)], 12.0f, 1e-6f);
    KEEL_CHECK_NEAR(pool.slot(0).pressure, 0.5f, 1e-6f); // by MPE channel
    KEEL_CHECK_NEAR(pool.slot(1).pressure, 0.0f, 1e-6f);
    processor::ModulationSample sample;
    KEEL_REQUIRE(rig.host.instance().feeds().modulation.read(sample));
    KEEL_CHECK_EQ(sample.count, 5u); // the built-in sources, the MSEG among them
}

KEEL_TEST(poly_synth_matrix_travels_with_the_state) {
    Rig rig;
    PolySynth& synth = rig.synth();
    KEEL_REQUIRE_EQ(synth.matrix().connections().size(), std::size_t{2});
    KEEL_REQUIRE(synth.matrix().connection(1) != nullptr);
    static_cast<void>(rig.render(64)); // the default plan is adopted
    synth.matrix().connection(1)->depth = 0.25f;
    KEEL_REQUIRE(synth.commitMatrix().ok());
    static_cast<void>(rig.render(64));
    KEEL_CHECK_EQ(synth.runtime()->adoptions(), std::uint64_t{2});
    state::Tree tree;
    rig.host.instance().save(tree, processor::StateContext::Preset);
    KEEL_CHECK(tree.findChild("poly-synth") != nullptr);
    synth.matrix().connection(1)->depth = 0.03f;
    KEEL_REQUIRE(rig.host.instance().load(tree, processor::StateContext::Preset).ok());
    KEEL_CHECK_NEAR(synth.matrix().connection(1)->depth, 0.25f, 1e-6f);
    static_cast<void>(rig.render(64)); // the reloaded plan is adopted
    KEEL_CHECK_EQ(synth.runtime()->adoptions(), std::uint64_t{3});
    // A bad matrix in the state is refused.
    state::Tree bad = tree;
    bad.child("poly-synth").child("matrix").child("connections").set("count", std::int64_t{999});
    KEEL_CHECK(!rig.host.instance().load(bad, processor::StateContext::Preset).ok());
}

KEEL_TEST(poly_synth_is_registered_and_realtime_safe) {
    examples::registerPolySynth();
    examples::registerPolySynth();
    bool found = false;
    for (const auto& info : render::registeredModels()) {
        found = found || info.name == "keel.PolySynth";
    }
    KEEL_CHECK(found);
    Rig rig;
    for (std::int16_t k = 0; k < 8; ++k) {
        KEEL_CHECK(rig.host.eventsIn().push(events::Event::makeNoteOn(0, note(static_cast<std::int16_t>(48 + k)), 0.7f)));
    }
    static_cast<void>(rig.render(512));
    KEEL_CHECK_REALTIME_SAFE("poly synth process", [&]() noexcept {
        static_cast<void>(rig.host.eventsIn().push(events::Event::makeNoteOn(3, note(80), 0.7f)));
        static_cast<void>(rig.host.eventsIn().push(events::Event::makeNoteOff(200, note(80), 0.5f)));
        static_cast<void>(rig.host.process(512, rig.position));
        rig.position += 512;
    });
}

KEEL_TEST(poly_synth_output_does_not_depend_on_the_worker_count) {
    // The same score through the chunk tasks with 0, 1, 2, 4 and 7 workers is bit-identical:
    // each chunk owns its buffers and the audio thread sums them in chunk order.
    struct Score {
        base::SamplePosition position;
        events::Event event;
    };
    std::vector<Score> score;
    for (std::int16_t k = 0; k < 24; ++k) {
        score.push_back({static_cast<base::SamplePosition>(50 + 40 * k), events::Event::makeNoteOn(0, note(static_cast<std::int16_t>(40 + k), 0, k + 1), 0.8f)});
    }
    score.push_back({700, events::Event::makeExpression(0, note(-1, -1, 2), events::ExpressionKind::Tuning, 1.5)});
    for (std::int16_t k = 0; k < 12; ++k) {
        score.push_back({static_cast<base::SamplePosition>(1800 + 30 * k), events::Event::makeNoteOff(0, note(static_cast<std::int16_t>(40 + k), 0, k + 1), 0.5f)});
    }
    score.push_back({2600, events::Event::makeMidi1(0, 0xB0, 1, 100, 3, 0)});
    std::vector<float> reference;
    for (const std::uint32_t workers : {0u, 1u, 2u, 4u, 7u}) {
        Rig rig;
        KEEL_REQUIRE(rig.configured);
        rt::WorkerPool pool(rig.nrt);
        if (workers > 0) {
            rt::WorkerPool::Config config;
            config.workers = workers;
            config.priority = base::ThreadPriority::High;
            config.requireRealtime = false;
            // Deadlines no scheduler delay reaches, on both sides, so that no block can be
            // abandoned: this test is about results. The host passed no budget, so the instance
            // derived one from the frames, 10.7 ms for 512 at 48 kHz, which with the default
            // 500 ms barrier left it the convolver's exposure: the test's own normal-priority
            // thread, starved past either deadline, abandons a block, and the block is silent.
            config.barrierNanos = kNoSchedulerDelayReaches;
            KEEL_REQUIRE(pool.start(rig.nrt, config).ok());
            rig.host.setWorkers(&pool);
            rig.host.setBudgetNanos(kNoSchedulerDelayReaches);
        }
        std::vector<float> rendered;
        std::size_t next = 0;
        for (int block = 0; block < 12; ++block) {
            while (next < score.size() && score[next].position < rig.position + 512) {
                events::Event e = score[next].event;
                e.frame = static_cast<base::Frames>(score[next].position - rig.position);
                KEEL_REQUIRE(rig.host.eventsIn().push(e));
                ++next;
            }
            static_cast<void>(rig.host.process(512, rig.position));
            for (base::Frames f = 0; f < 512; ++f) {
                rendered.push_back(rig.host.output().at(0, f));
                rendered.push_back(rig.host.output().at(1, f));
            }
            rig.position += 512;
        }
        const rt::Executor::Stats& stats = rig.synth().executor().stats();
        if (workers == 0) {
            reference = rendered;
            float energy = 0.0f;
            for (const float v : reference) {
                energy += v * v;
            }
            KEEL_CHECK(energy > 1.0f);
            KEEL_CHECK_EQ(stats.serialBlocks, std::uint64_t{12});
        } else {
            KEEL_CHECK(rendered == reference);
            KEEL_CHECK_EQ(stats.parallelBlocks, std::uint64_t{12});
            KEEL_CHECK_EQ(stats.abandonedBlocks, std::uint64_t{0});
            rig.host.setWorkers(nullptr);
            pool.stop(rig.nrt);
        }
    }
}

KEEL_TEST(poly_synth_parallel_block_is_realtime_safe) {
    Rig rig;
    KEEL_REQUIRE(rig.configured);
    rt::WorkerPool pool(rig.nrt);
    rt::WorkerPool::Config config;
    config.workers = 3;
    config.priority = base::ThreadPriority::High;
    config.requireRealtime = false;
    // Both deadlines out of a scheduler's reach, as in the worker-count test: the subject is
    // realtime safety, and the last check needs both blocks dispatched, which an abandoned first
    // block (the cool-down after it runs serially) or a worker not back in time would prevent.
    config.barrierNanos = kNoSchedulerDelayReaches;
    KEEL_REQUIRE(pool.start(rig.nrt, config).ok());
    rig.host.setWorkers(&pool);
    rig.host.setBudgetNanos(kNoSchedulerDelayReaches);
    for (std::int16_t k = 0; k < 16; ++k) {
        KEEL_CHECK(rig.host.eventsIn().push(events::Event::makeNoteOn(0, note(static_cast<std::int16_t>(48 + k)), 0.7f)));
    }
    static_cast<void>(rig.render(512));
    KEEL_CHECK_REALTIME_SAFE("poly synth block with workers", [&]() noexcept {
        static_cast<void>(rig.host.process(512, rig.position));
        rig.position += 512;
    });
    KEEL_CHECK(rig.synth().executor().stats().parallelBlocks >= 2);
    rig.host.setWorkers(nullptr);
    pool.stop(rig.nrt);
}

// --- a chunk job given up while a task of it is still inside it (docs/MULTICORE.md section 4) --

namespace {

/// FNV-1a over values, for fingerprints of what a chunk job owns.
class Fingerprint {
public:
    template <class T>
    void add(T value) noexcept {
        static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>,
                      "values only: a struct's padding is not part of it");
        unsigned char bytes[sizeof(T)];
        std::memcpy(bytes, &value, sizeof(T));
        for (const unsigned char b : bytes) {
            hash_ = (hash_ ^ b) * 1099511628211ull;
        }
    }
    [[nodiscard]] std::uint64_t value() const noexcept { return hash_; }

private:
    std::uint64_t hash_ = 14695981039346656037ull;
};

} // namespace

namespace keel::examples {

/// The tests' access to the chunk probe and to what a chunk job owns (PolySynth's friend).
struct PolySynthTesting {
    /// What a chunk job owns, as three fingerprints. `inputs`: the segment table, the frame count
    /// and the edition, and what each control segment reads, the controls staged for its tick and
    /// the tick's history row. `voices`: both editions' oscillators, filters, levels and pans, and
    /// the batches. `mixes`: the chunk mixes over the job's frames, and which chunks rendered every
    /// segment.
    struct Print {
        std::uint64_t inputs = 0;
        std::uint64_t voices = 0;
        std::uint64_t mixes = 0;
    };

    static void setChunkProbe(PolySynth& synth, PolySynth::ChunkProbe probe, void* context) noexcept {
        synth.chunkProbe_ = probe;
        synth.chunkProbeContext_ = context;
    }
    /// Whether the chunk's task rendered every segment of the last job.
    [[nodiscard]] static bool chunkRendered(const PolySynth& synth, std::uint32_t chunk) noexcept {
        return synth.chunkRendered_[chunk];
    }

    [[nodiscard]] static Print print(const PolySynth& synth) noexcept {
        Fingerprint inputs;
        inputs.add(synth.segmentCount_);
        inputs.add(synth.jobFrames_);
        inputs.add(synth.jobBatching_);
        inputs.add(synth.history_.rows()); // a task's lookups of the history read the row count too
        for (std::uint32_t i = 0; i < synth.segmentCount_; ++i) {
            const PolySynth::SegmentSpan& segment = synth.segments_[i];
            inputs.add(segment.start);
            inputs.add(segment.length);
            inputs.add(segment.grid);
            if (!segment.grid) {
                continue;
            }
            inputs.add(segment.controls.waveform);
            inputs.add(segment.controls.cutoff);
            inputs.add(segment.controls.resonance);
            inputs.add(segment.controls.filterEnv);
            for (const PolySynth::VoiceTick& rec : synth.history_.at(segment.start)) {
                inputs.add(rec.amplitude);
                inputs.add(rec.hz);
                inputs.add(rec.cutoffMod);
                inputs.add(rec.filterEnv);
                inputs.add(rec.pan);
                inputs.add(rec.sequence);
                inputs.add(rec.active);
            }
        }
        Fingerprint voices;
        for (const PolySynth::Voice& voice : synth.voices_) {
            voices.add(voice.oscillator.phase());
            voices.add(voice.oscillator.increment());
            voices.add(voice.oscillator.waveform());
            voices.add(voice.filter.coefficients().a1);
            voices.add(voice.filter.coefficients().a2);
            voices.add(voice.filter.coefficients().a3);
            voices.add(voice.filter.coefficients().k);
            voices.add(voice.filter.state().ic1eq);
            voices.add(voice.filter.state().ic2eq);
            voices.add(voice.sequence);
            voices.add(voice.sounding);
            voices.add(voice.amplitude);
            voices.add(voice.pan);
        }
        for (const detail::VoiceBatch& batch : synth.batches_) {
            for (int lane = 0; lane < detail::VoiceBatch::kLanes; ++lane) {
                voices.add(batch.oscillator.phase[lane]);
                voices.add(batch.oscillator.increment[lane]);
                voices.add(batch.filter.a1[lane]);
                voices.add(batch.filter.a2[lane]);
                voices.add(batch.filter.a3[lane]);
                voices.add(batch.filter.k[lane]);
                voices.add(batch.filter.ic1[lane]);
                voices.add(batch.filter.ic2[lane]);
                voices.add(batch.left[lane]);
                voices.add(batch.right[lane]);
            }
            voices.add(batch.oscillator.width);
            voices.add(batch.oscillator.waveform);
        }
        Fingerprint mixes;
        for (std::uint32_t c = 0; c < PolySynth::kChunks; ++c) {
            mixes.add(synth.chunkRendered_[c]);
            for (std::uint32_t channel = 0; channel < 2; ++channel) {
                for (Frames f = 0; f < synth.jobFrames_ && f < synth.chunkMix_[c][channel].size(); ++f) {
                    mixes.add(synth.chunkMix_[c][channel][f]);
                }
            }
        }
        return Print{inputs.value(), voices.value(), mixes.value()};
    }
};

} // namespace keel::examples

namespace {

using keel::examples::PolySynthTesting;

/// The budget of a block whose job is meant to be abandoned. It passes while the audio thread waits
/// for the chunks its worker source holds, so the job is given up whatever the scheduler does.
constexpr std::uint64_t kAbandonBudgetNanos = 2'000'000;
constexpr std::uint32_t kNoChunk = ~0u;

/// A worker source that leaves a chunk job late, as a host's thread pool would whose threads took
/// its tasks and then lost the processor (the grain engine's LateJob, with one task stopped inside
/// its body). dispatch() marks the level as handed out and renders the chunks of `rendered` (a bit
/// per chunk) itself, on the audio thread inside dispatch, before any deadline can pass. When
/// `inside` names a chunk, a thread of the source's own starts that chunk's task while the job is
/// live, and the synth's chunk probe stops it just after its first check of TaskSet::abandoned(),
/// where an operating system can stop any thread. A participant of the source's own enters the job,
/// and dispatch() returns once it is in, so the audio thread finds nothing to claim and gives the job
/// up when its budget passes, and the set stays busy until letGo(). It helps once. Its threads exist
/// before the first block, because dispatch() runs on the audio thread, which may not start one.
class HeldJob final : public rt::WorkerSource {
public:
    HeldJob(const base::NonRealtime& nrt, std::uint32_t rendered, std::uint32_t inside)
        : inside_(inside), keeperContext_(nrt, {}), insideContext_(nrt, {}), closingContext_(nrt, {}),
          keeper_([this]() { keep(); }), runner_([this]() { runInside(); }) {
        for (std::uint32_t chunk = 0; chunk < PolySynth::kChunks; ++chunk) {
            rendered_[chunk] = (rendered >> chunk & 1u) != 0u;
        }
    }
    ~HeldJob() override {
        if (set_ != nullptr && !left_.load(std::memory_order_acquire)) {
            rt::RealtimeScope scope(closingContext_); // a test that stopped early still lets the job go
            resume();
            letGo(scope.token());
        }
        go_.store(true, std::memory_order_release); // threads never dispatched leave at once
        resume_.store(true, std::memory_order_release);
        keeper_.join();
        runner_.join();
    }
    HeldJob(const HeldJob&) = delete;
    HeldJob& operator=(const HeldJob&) = delete;

    [[nodiscard]] std::uint32_t workerCount() const noexcept override { return 1; }
    [[nodiscard]] bool realtimeReady() const noexcept override { return true; }
    bool dispatch(rt::TaskSet& set, rt::Realtime& rt) noexcept override {
        if (set_ != nullptr) {
            return false;
        }
        set_ = &set;
        job_ = set.job();
        set.hold(1); // the participant that keeps the job
        set.closeLevel(0);
        for (std::uint32_t chunk = 0; chunk < PolySynth::kChunks; ++chunk) {
            if (rendered_[chunk]) {
                set.runIndexed(0, chunk, 1, rt);
            }
        }
        armed_.store(inside_ != kNoChunk, std::memory_order_release);
        go_.store(true, std::memory_order_release);
        // Back to the audio thread once the participant is inside the job and the chunk task is
        // stopped inside its body, so that the set is busy from here until letGo().
        const std::uint32_t participants = inside_ != kNoChunk ? 2u : 1u;
        const std::uint64_t deadline = base::monotonicNanos() + kNoSchedulerDelayReaches;
        while (set.participants() < participants ||
               (inside_ != kNoChunk && !stopped_.load(std::memory_order_acquire))) {
            if (base::monotonicNanos() > deadline) {
                gateFailed_.store(true, std::memory_order_release);
                break;
            }
            rt::spinPause();
        }
        return true;
    }

    /// The synth's chunk probe: stops the task of chunk `inside`, the first time it passes a check,
    /// until resume().
    static void probe(void* context, std::uint32_t chunk, std::uint32_t segment) noexcept {
        auto* self = static_cast<HeldJob*>(context);
        if (chunk != self->inside_ || segment != 0 ||
            !self->armed_.exchange(false, std::memory_order_acq_rel)) {
            return;
        }
        self->stopped_.store(true, std::memory_order_release);
        if (!rt::testing::waitFor(self->resume_, 10 * kNoSchedulerDelayReaches)) {
            self->gateFailed_.store(true, std::memory_order_release);
        }
    }

    /// The stopped task gets the processor back: it runs on from its check, and is done.
    void resume() noexcept {
        resume_.store(true, std::memory_order_release);
        if (inside_ != kNoChunk && set_ != nullptr &&
            !rt::testing::waitFor(insideDone_, kNoSchedulerDelayReaches)) {
            gateFailed_.store(true, std::memory_order_release);
        }
    }
    /// The tasks nobody started run late, from their first instruction, as a preempted participant's
    /// do when it gets the processor back (the grain engine's LateJob::finish). A test that wants
    /// them run calls this before letGo(), which marks them done without running them.
    void runLate(rt::Realtime& rt) noexcept {
        const rt::TaskFunction function = set_->function();
        for (std::uint32_t chunk = 0; chunk < PolySynth::kChunks; ++chunk) {
            if (!rendered_[chunk] && chunk != inside_) {
                function.run(function.context, chunk, 3, rt);
            }
        }
    }
    /// The job lets go: the tasks nobody ran are marked done (their job was given up, so none of
    /// them runs) and the participant leaves. After resume().
    void letGo(rt::Realtime& rt) noexcept {
        for (std::uint32_t chunk = 0; chunk < PolySynth::kChunks; ++chunk) {
            if (!rendered_[chunk] && chunk != inside_) {
                set_->runIndexed(0, chunk, 3, rt);
            }
        }
        if (!rt::testing::waitFor(left_, kNoSchedulerDelayReaches)) {
            gateFailed_.store(true, std::memory_order_release);
        }
    }
    /// The order the test imposes did not happen (a wait timed out).
    [[nodiscard]] bool gateFailed() const noexcept { return gateFailed_.load(std::memory_order_acquire); }

private:
    void keep() noexcept {
        if (!rt::testing::waitFor(go_, 10 * kNoSchedulerDelayReaches) || set_ == nullptr) {
            return;
        }
        {
            rt::RealtimeScope scope(keeperContext_);
            static_cast<void>(
                set_->run(1, scope.token(), base::monotonicNanos() + kNoSchedulerDelayReaches, job_));
        }
        set_->release();
        left_.store(true, std::memory_order_release);
    }
    void runInside() noexcept {
        if (!rt::testing::waitFor(go_, 10 * kNoSchedulerDelayReaches) || set_ == nullptr ||
            inside_ == kNoChunk) {
            return;
        }
        {
            rt::RealtimeScope scope(insideContext_);
            set_->runIndexed(0, inside_, 2, scope.token());
        }
        insideDone_.store(true, std::memory_order_release);
    }

    bool rendered_[PolySynth::kChunks] = {};
    std::uint32_t inside_ = kNoChunk;
    rt::RealtimeThreadContext keeperContext_;  ///< the participant's
    rt::RealtimeThreadContext insideContext_;  ///< the stopped task's
    rt::RealtimeThreadContext closingContext_; ///< the destructor's, on the test's thread
    std::atomic<bool> go_{false};
    std::atomic<bool> armed_{false};
    std::atomic<bool> stopped_{false};
    std::atomic<bool> resume_{false};
    std::atomic<bool> insideDone_{false};
    std::atomic<bool> left_{false};
    std::atomic<bool> gateFailed_{false};
    rt::TaskSet* set_ = nullptr;
    std::uint64_t job_ = 0;
    std::thread keeper_;
    std::thread runner_;
};

} // namespace

namespace {

constexpr base::Frames kBlockFrames = 512;
constexpr int kStalledBlock = 6; ///< the block whose job is abandoned
constexpr int kLateBlocks = 16;

/// The late-job score, block by block: three notes from block 0 (voices 0 to 2, all in chunk 0)
/// and, in the block after the abandoned one, a fourth note, a controller and the waveform
/// automated to Pulse, so that a block run while the job is held differs from the abandoned one in
/// its segment table, its tick rows and its controls.
bool pushLateScore(Rig& rig, int block) {
    bool pushed = true;
    if (block == 0) {
        pushed = rig.host.eventsIn().push(events::Event::makeNoteOn(0, note(48, 0, 1), 0.8f)) && pushed;
        pushed = rig.host.eventsIn().push(events::Event::makeNoteOn(0, note(55, 0, 2), 0.7f)) && pushed;
        pushed = rig.host.eventsIn().push(events::Event::makeNoteOn(0, note(60, 0, 3), 0.9f)) && pushed;
    }
    if (block == kStalledBlock + 1) {
        pushed = rig.host.eventsIn().push(events::Event::makeNoteOn(100, note(64, 0, 4), 0.8f)) && pushed;
        pushed = rig.host.eventsIn().push(events::Event::makeMidi1(300, 0xB0, 1, 64, 3, 0)) && pushed;
        rig.host.pushAutomation(0, PolySynth::table().indexOf(PolySynth::kWaveformId).value_or(0), 2.0f);
    }
    return pushed;
}

enum class Resume : std::uint8_t { BeforeTheNextBlock, AfterTheNextBlock };

struct LateRun {
    std::vector<float> output;              ///< left and right interleaved
    PolySynthTesting::Print atAbandon;      ///< after the abandoned block
    PolySynthTesting::Print afterNextBlock; ///< after the block that followed it, the job still held
    PolySynthTesting::Print afterResume;    ///< after the stopped task ran on and was done
    rt::Executor::Stats executor{};
    bool stoppedAtItsNextCheck = false; ///< the task that ran on did not render the rest of its chunk
    bool configured = false;
    bool pushed = true;
    bool gateFailed = false;
};

/// The late-job score with block 6's job given up while chunk 0's task is stopped just after its
/// first check. HeldJob renders chunks 1 and 2 itself and leaves chunk 3's task (no voice sounds
/// there) to letGo(), so the job stays held until then whenever chunk 0's task runs on. The task
/// resumes before block 7 or after it, and the job lets go after block 7 either way, so both runs
/// hold the job over the same blocks. `batching` picks the voice edition; `flipEdition` switches it
/// while the task is stopped, and back once the task is done.
LateRun renderWithALateTask(Resume resume, bool batching, bool flipEdition = false) {
    LateRun run;
    Rig rig(kBlockFrames);
    run.configured = rig.configured;
    PolySynth& synth = rig.synth();
    synth.setBatching(batching);
    synth.reset();
    HeldJob held(rig.nrt, 0b0110u, 0);
    PolySynthTesting::setChunkProbe(synth, &HeldJob::probe, &held);
    for (int block = 0; block < kLateBlocks; ++block) {
        run.pushed = pushLateScore(rig, block) && run.pushed;
        const bool stalled = block == kStalledBlock;
        rig.host.setWorkers(stalled ? &held : nullptr);
        rig.host.setBudgetNanos(stalled ? kAbandonBudgetNanos : kNoSchedulerDelayReaches);
        static_cast<void>(rig.host.process(kBlockFrames, rig.position));
        for (base::Frames f = 0; f < kBlockFrames; ++f) {
            run.output.push_back(rig.host.output().at(0, f));
            run.output.push_back(rig.host.output().at(1, f));
        }
        rig.position += kBlockFrames;
        if (stalled) {
            run.atAbandon = PolySynthTesting::print(synth);
            if (resume == Resume::BeforeTheNextBlock) {
                held.resume();
                run.afterResume = PolySynthTesting::print(synth);
                run.stoppedAtItsNextCheck = !PolySynthTesting::chunkRendered(synth, 0);
            }
        }
        if (block == kStalledBlock + 1) {
            run.afterNextBlock = PolySynthTesting::print(synth);
            if (resume == Resume::AfterTheNextBlock) {
                if (flipEdition) {
                    synth.setBatching(!batching); // Control, between blocks: the late job keeps its own
                }
                held.resume();
                run.afterResume = PolySynthTesting::print(synth);
                run.stoppedAtItsNextCheck = !PolySynthTesting::chunkRendered(synth, 0);
                synth.setBatching(batching);
            }
            rt::RealtimeScope scope(rig.host.threadContext());
            held.letGo(scope.token());
        }
    }
    run.executor = synth.executor().stats();
    run.gateFailed = held.gateFailed();
    PolySynthTesting::setChunkProbe(synth, nullptr, nullptr);
    return run;
}

} // namespace

KEEL_TEST(poly_synth_a_late_chunk_task_reads_only_what_its_job_was_given) {
    // Block 6's job is given up while chunk 0's task is stopped just after its first check of
    // TaskSet::abandoned(), the place an operating system can preempt it. Block 7 runs while the
    // task is still inside, and the task runs on either before block 7 or after it. A late task may
    // read and write only what its job was given, and the synth may touch none of that until the
    // task is gone: so block 7 leaves the job's inputs and voices as block 6 left them, the task does
    // the same thing in both runs, and the two outputs are the same, sample for sample. Both voice
    // editions, and the edition switched by Control while the task is stopped, which the late job
    // does not see: it renders in the edition it started with.
    for (const bool batching : {true, false}) {
        const LateRun early = renderWithALateTask(Resume::BeforeTheNextBlock, batching);
        const LateRun late = renderWithALateTask(Resume::AfterTheNextBlock, batching);
        const LateRun flipped = renderWithALateTask(Resume::AfterTheNextBlock, batching, true);
        KEEL_REQUIRE(early.configured && late.configured && flipped.configured);
        KEEL_REQUIRE(early.pushed && late.pushed && flipped.pushed);
        KEEL_REQUIRE(!early.gateFailed && !late.gateFailed && !flipped.gateFailed);
        KEEL_CHECK_EQ(flipped.afterResume.voices, late.afterResume.voices);
        KEEL_CHECK_EQ(flipped.afterResume.mixes, late.afterResume.mixes);
        KEEL_REQUIRE_EQ(early.output.size(), late.output.size());
        const Difference d = compareRenders(early.output, late.output);
        float energy = 0.0f;
        for (std::size_t i = static_cast<std::size_t>(kStalledBlock + 2) * kBlockFrames * 2;
             i < late.output.size(); ++i) {
            energy += late.output[i] * late.output[i];
        }
        std::printf("late chunk task (%s): job inputs %016llx at the abandon, %016llx after block 7 "
                    "(task still inside); voices after the task %016llx resumed early, %016llx resumed "
                    "late; mixes %016llx, %016llx; %zu of %zu samples differ, the first at frame %zu; "
                    "abandoned blocks %llu, skipped %llu; energy after block 7 %.3g\n",
                    batching ? "batched" : "scalar", static_cast<unsigned long long>(late.atAbandon.inputs),
                    static_cast<unsigned long long>(late.afterNextBlock.inputs),
                    static_cast<unsigned long long>(early.afterResume.voices),
                    static_cast<unsigned long long>(late.afterResume.voices),
                    static_cast<unsigned long long>(early.afterResume.mixes),
                    static_cast<unsigned long long>(late.afterResume.mixes), d.samples, early.output.size(),
                    d.firstFrame, static_cast<unsigned long long>(late.executor.abandonedBlocks),
                    static_cast<unsigned long long>(late.executor.skippedBlocks),
                    static_cast<double>(energy));
        KEEL_CHECK_EQ(late.executor.abandonedBlocks, std::uint64_t{1});
        // The task that ran on stopped at its next check, its job having been given up.
        KEEL_CHECK(early.stoppedAtItsNextCheck);
        KEEL_CHECK(late.stoppedAtItsNextCheck);
        KEEL_CHECK(flipped.stoppedAtItsNextCheck);
        // The synth kept off what the job owns while the task was inside it.
        KEEL_CHECK_EQ(late.afterNextBlock.inputs, late.atAbandon.inputs);
        KEEL_CHECK_EQ(late.afterNextBlock.voices, late.atAbandon.voices);
        // The task read only what its job was given, whenever it ran on.
        KEEL_CHECK_EQ(late.afterResume.voices, early.afterResume.voices);
        KEEL_CHECK_EQ(late.afterResume.mixes, early.afterResume.mixes);
        KEEL_CHECK_EQ(d.samples, std::size_t{0});
        KEEL_CHECK(energy > 1.0f);
    }
}

namespace {

/// Blocks of 500 frames: their starts drift against the 32-frame grid, so a block can begin
/// between two ticks, where a voice that restarts waits for the next one.
constexpr base::Frames kOffGridBlock = 500;

/// How a run below loses block 6's job and gets it back.
struct LatePlan {
    bool abandon = true;        ///< false: the reference, which never offers a worker source
    std::uint32_t rendered = 0; ///< the chunks HeldJob renders itself, a bit per chunk
    /// A chunk whose task stops after its first check and runs on right after block 6.
    std::uint32_t inside = kNoChunk;
    int letGoAfter = kStalledBlock; ///< the job lets go after this block (6: before block 7, nothing held)
    int resetAfter = -1;            ///< Instance::reset() after this block (-1: never)
};

struct HeldRun {
    std::vector<float> output;                   ///< left and right interleaved
    PolySynthTesting::Print atAbandon;           ///< right after block 6
    std::vector<PolySynthTesting::Print> prints; ///< after each block (and its reset, if any)
    PolySynthTesting::Print afterConfigure;      ///< after the configure() tried while the job was held
    PolySynthTesting::Print afterLate;           ///< after the tasks nobody started ran late
    std::vector<bool> inFlight;                  ///< jobInFlight() after each block
    PolySynth::Stats stats{};
    rt::Executor::Stats executor{};
    bool configureRefused = false; ///< that configure() came back Busy
    bool configured = false;
    bool pushed = true;
    bool gateFailed = false;
};

/// `score` in 500-frame blocks, with block 6's job given up as `plan` says. While the job is still
/// held, just before it lets go, the run tries configure() and runs the tasks nobody started.
HeldRun renderLatePlan(const LatePlan& plan, const std::vector<Timed>& score, int blocks) {
    HeldRun run;
    Rig rig(512);
    run.configured = rig.configured;
    PolySynth& synth = rig.synth();
    HeldJob held(rig.nrt, plan.rendered, plan.inside);
    PolySynthTesting::setChunkProbe(synth, &HeldJob::probe, &held);
    std::size_t next = 0;
    for (int block = 0; block < blocks; ++block) {
        while (next < score.size() &&
               score[next].position < rig.position + static_cast<base::SamplePosition>(kOffGridBlock)) {
            events::Event e = score[next].event;
            e.frame = static_cast<base::Frames>(score[next].position - rig.position);
            run.pushed = rig.host.eventsIn().push(e) && run.pushed;
            ++next;
        }
        const bool stalled = plan.abandon && block == kStalledBlock;
        rig.host.setWorkers(stalled ? &held : nullptr);
        rig.host.setBudgetNanos(stalled ? kAbandonBudgetNanos : kNoSchedulerDelayReaches);
        static_cast<void>(rig.host.process(kOffGridBlock, rig.position));
        for (base::Frames f = 0; f < kOffGridBlock; ++f) {
            run.output.push_back(rig.host.output().at(0, f));
            run.output.push_back(rig.host.output().at(1, f));
        }
        rig.position += kOffGridBlock;
        if (stalled) {
            run.atAbandon = PolySynthTesting::print(synth);
            if (plan.inside != kNoChunk) {
                held.resume();
            }
        }
        if (block == plan.resetAfter) {
            rig.host.instance().reset();
        }
        run.prints.push_back(PolySynthTesting::print(synth));
        run.inFlight.push_back(synth.jobInFlight());
        if (plan.abandon && block == plan.letGoAfter) {
            // What a reconfiguration would ask for: it frees what the job owns.
            processor::Configure configure;
            configure.nrt = &rig.nrt;
            const base::Status status = synth.configure(configure);
            run.configureRefused = !status.ok() && status.error().is(base::BaseError::Busy);
            run.afterConfigure = PolySynthTesting::print(synth);
            rt::RealtimeScope scope(rig.host.threadContext());
            held.runLate(scope.token());
            run.afterLate = PolySynthTesting::print(synth);
            held.letGo(scope.token());
        }
    }
    run.stats = synth.stats();
    run.executor = synth.executor().stats();
    run.gateFailed = held.gateFailed();
    PolySynthTesting::setChunkProbe(synth, nullptr, nullptr);
    return run;
}

bool sameJob(const PolySynthTesting::Print& a, const PolySynthTesting::Print& b) {
    return a.inputs == b.inputs && a.voices == b.voices && a.mixes == b.mixes;
}

/// Frames [from, to) of two interleaved renders: how many samples differ.
std::size_t differencesIn(const std::vector<float>& a, const std::vector<float>& b, base::Frames from,
                          base::Frames to) {
    std::size_t n = 0;
    for (std::size_t i = 2 * static_cast<std::size_t>(from);
         i < 2 * static_cast<std::size_t>(to) && i < a.size() && i < b.size(); ++i) {
        n += a[i] != b[i] ? 1u : 0u;
    }
    return n;
}
float peakIn(const std::vector<float>& a, base::Frames from, base::Frames to) {
    float peak = 0.0f;
    for (std::size_t i = 2 * static_cast<std::size_t>(from);
         i < 2 * static_cast<std::size_t>(to) && i < a.size(); ++i) {
        peak = std::max(peak, std::fabs(a[i]));
    }
    return peak;
}

/// The first control tick at or after the start of 500-frame block `block`.
base::Frames firstTickOf(int block) {
    const auto start = static_cast<base::Frames>(block) * kOffGridBlock;
    return (start + PolySynth::kControlInterval - 1) / PolySynth::kControlInterval *
           PolySynth::kControlInterval;
}

std::vector<Timed> threeNotesInChunk0() {
    std::vector<Timed> score;
    score.push_back({0, events::Event::makeNoteOn(0, note(48, 0, 1), 0.8f)});
    score.push_back({0, events::Event::makeNoteOn(0, note(55, 0, 2), 0.7f)});
    score.push_back({0, events::Event::makeNoteOn(0, note(60, 0, 3), 0.9f)});
    return score;
}

} // namespace

KEEL_TEST(poly_synth_an_abandoned_job_keeps_the_voices_until_it_lets_go) {
    // Block 6's job is given up with chunk 1 rendered and the tasks of chunks 0, 2 and 3 still held
    // by the worker source, and the job holds on through blocks 7 to 9; a fourth note arrives in
    // block 8. The synth keeps off what the job owns all that time: blocks 6 to 9 are silent, and
    // nothing the job owns changes - not by those blocks, not by a configure(), which is refused,
    // and not by the held tasks when they run late, each stopping at its first check. Block 10
    // takes the voices back. Every voice sounding then missed frames, so each is silent until block
    // 10's first tick and starts from rest there, with the note that arrived meanwhile. Whether or
    // not the job had rendered chunk 0, where the voices are, the output from block 10 on is the same.
    std::vector<Timed> score = threeNotesInChunk0();
    score.push_back({8 * static_cast<base::SamplePosition>(kOffGridBlock) + 100,
                     events::Event::makeNoteOn(0, note(67, 0, 4), 0.8f)});
    constexpr int kBlocks = 16;
    constexpr int kBack = 10; // the first block after the job let go
    LatePlan plan;
    plan.rendered = 0b0010u;
    plan.letGoAfter = kBack - 1;
    const HeldRun run = renderLatePlan(plan, score, kBlocks);
    LatePlan chunk0Rendered = plan;
    chunk0Rendered.rendered = 0b0001u;
    const HeldRun other = renderLatePlan(chunk0Rendered, score, kBlocks);
    LatePlan none;
    none.abandon = false;
    const HeldRun reference = renderLatePlan(none, score, kBlocks);
    KEEL_REQUIRE(run.configured && other.configured && reference.configured);
    KEEL_REQUIRE(run.pushed && other.pushed && reference.pushed);
    KEEL_REQUIRE(!run.gateFailed && !other.gateFailed);
    const base::Frames stalled = kStalledBlock * kOffGridBlock;
    const base::Frames back = kBack * kOffGridBlock;
    const base::Frames tick = firstTickOf(kBack);
    const base::Frames end = kBlocks * kOffGridBlock;
    std::size_t unchanged = 0;
    for (int block = kStalledBlock; block < kBack; ++block) {
        unchanged += sameJob(run.prints[static_cast<std::size_t>(block)], run.atAbandon) ? 1u : 0u;
    }
    std::printf(
        "held job: %zu of 4 held prints unchanged, configure %s and %s, the late tasks %s; held blocks %llu, "
        "reclaims %llu, restarted voices %llu (%llu with chunk 0 rendered); peak %.3g over blocks 6 to 9, "
        "%.3g before block 10's first tick (frame %u), %.3g after; %zu samples from block 10 differ "
        "between the runs\n",
        unchanged, run.configureRefused ? "refused" : "accepted",
        sameJob(run.afterConfigure, run.atAbandon) ? "changed nothing" : "changed the job",
        sameJob(run.afterLate, run.atAbandon) ? "touched nothing" : "touched the job",
        static_cast<unsigned long long>(run.stats.heldBlocks),
        static_cast<unsigned long long>(run.stats.reclaims),
        static_cast<unsigned long long>(run.stats.restartedVoices),
        static_cast<unsigned long long>(other.stats.restartedVoices),
        static_cast<double>(peakIn(run.output, stalled, back)),
        static_cast<double>(peakIn(run.output, back, tick)), tick,
        static_cast<double>(peakIn(run.output, tick, end)),
        differencesIn(run.output, other.output, back, end));
    KEEL_CHECK_EQ(run.executor.abandonedBlocks, std::uint64_t{1});
    KEEL_CHECK_EQ(run.executor.skippedBlocks, std::uint64_t{0}); // a held block does not ask the executor
    KEEL_CHECK(!run.inFlight[kStalledBlock - 1]);
    for (int block = kStalledBlock; block < kBack; ++block) {
        KEEL_CHECK(run.inFlight[static_cast<std::size_t>(block)]);
    }
    KEEL_CHECK(!run.inFlight[kBack]);
    KEEL_CHECK_EQ(unchanged, std::size_t{4});
    KEEL_CHECK(run.configureRefused);
    KEEL_CHECK(sameJob(run.afterConfigure, run.atAbandon));
    KEEL_CHECK(sameJob(run.afterLate, run.atAbandon));
    KEEL_CHECK_EQ(run.stats.heldBlocks, std::uint64_t{3});
    KEEL_CHECK_EQ(run.stats.reclaims, std::uint64_t{1});
    KEEL_CHECK_EQ(run.stats.restartedVoices, std::uint64_t{3});
    KEEL_CHECK_EQ(other.stats.restartedVoices, std::uint64_t{3});
    KEEL_CHECK_EQ(differencesIn(run.output, reference.output, 0, stalled), std::size_t{0});
    KEEL_CHECK_EQ(peakIn(run.output, stalled, tick), 0.0f);
    KEEL_CHECK(peakIn(run.output, tick, end) > 0.01f);
    KEEL_CHECK_EQ(differencesIn(run.output, other.output, back, end), std::size_t{0});
}

KEEL_TEST(poly_synth_after_an_abandoned_job_the_voices_that_missed_frames_restart_and_the_rest_play_on) {
    // Block 6's job is given up and lets go before block 7, so no block is held; the voices sound in
    // chunk 0 only. When the worker source had rendered chunk 0, its voices missed nothing and play
    // on: everything but block 6 is the uninterrupted synth's, sample for sample. When it had not,
    // they missed block 6 and restart: silent until block 7's first tick and from rest after it,
    // the same whether chunk 0's task never started or stopped after its first check and ran on to
    // its next.
    const std::vector<Timed> score = threeNotesInChunk0();
    constexpr int kBlocks = 12;
    LatePlan playedOn;
    playedOn.rendered = 0b0011u;
    LatePlan missed;
    missed.rendered = 0b0110u;
    LatePlan stopped = missed;
    stopped.inside = 0;
    LatePlan none;
    none.abandon = false;
    const HeldRun on = renderLatePlan(playedOn, score, kBlocks);
    const HeldRun off = renderLatePlan(missed, score, kBlocks);
    const HeldRun partway = renderLatePlan(stopped, score, kBlocks);
    const HeldRun reference = renderLatePlan(none, score, kBlocks);
    KEEL_REQUIRE(on.configured && off.configured && partway.configured && reference.configured);
    KEEL_REQUIRE(on.pushed && off.pushed && partway.pushed && reference.pushed);
    KEEL_REQUIRE(!on.gateFailed && !off.gateFailed && !partway.gateFailed);
    const base::Frames stalled = kStalledBlock * kOffGridBlock;
    const base::Frames back = stalled + kOffGridBlock;
    const base::Frames tick = firstTickOf(kStalledBlock + 1);
    const base::Frames end = kBlocks * kOffGridBlock;
    std::printf("job let go before block 7: chunk 0 rendered - %zu samples after block 6 differ from the "
                "uninterrupted synth, %llu voices restarted; chunk 0 not rendered - %llu restarted, peak "
                "%.3g before block 7's first tick (frame %u) and %.3g after, %zu samples after block 6 "
                "differ from the uninterrupted synth and %zu from the run whose chunk 0 task stopped "
                "part-way (%llu restarted)\n",
                differencesIn(on.output, reference.output, back, end),
                static_cast<unsigned long long>(on.stats.restartedVoices),
                static_cast<unsigned long long>(off.stats.restartedVoices),
                static_cast<double>(peakIn(off.output, back, tick)), tick,
                static_cast<double>(peakIn(off.output, tick, end)),
                differencesIn(off.output, reference.output, back, end),
                differencesIn(off.output, partway.output, back, end),
                static_cast<unsigned long long>(partway.stats.restartedVoices));
    for (const HeldRun* run : {&on, &off, &partway}) {
        KEEL_CHECK_EQ(run->executor.abandonedBlocks, std::uint64_t{1});
        KEEL_CHECK_EQ(run->stats.heldBlocks, std::uint64_t{0});
        KEEL_CHECK_EQ(run->stats.reclaims, std::uint64_t{1});
        KEEL_CHECK_EQ(differencesIn(run->output, reference.output, 0, stalled), std::size_t{0});
        KEEL_CHECK_EQ(peakIn(run->output, stalled, back), 0.0f);
    }
    KEEL_CHECK_EQ(on.stats.restartedVoices, std::uint64_t{0});
    KEEL_CHECK_EQ(differencesIn(on.output, reference.output, back, end), std::size_t{0});
    KEEL_CHECK_EQ(off.stats.restartedVoices, std::uint64_t{3});
    KEEL_CHECK_EQ(partway.stats.restartedVoices, std::uint64_t{3});
    KEEL_CHECK_EQ(peakIn(off.output, back, tick), 0.0f);
    KEEL_CHECK(peakIn(off.output, tick, end) > 0.01f);
    KEEL_CHECK(differencesIn(off.output, reference.output, tick, end) > 0); // the voices did restart
    KEEL_CHECK_EQ(differencesIn(off.output, partway.output, back, end), std::size_t{0});
}

KEEL_TEST(poly_synth_a_reset_while_a_late_job_holds_the_voices_takes_effect_when_it_lets_go) {
    // A host resets the instance right after block 6, whose job was given up with chunk 0 (where
    // the voices are) rendered and the tasks of chunks 2 and 3 still held. The pool and the
    // modulation reset at once; the voices and the tick history are the job's until it lets go,
    // and reset then. Whether the job holds on through blocks 7 and 8 or lets go before block 7,
    // the output from block 7 on is that of a synth reset after block 6 without losing a job,
    // sample for sample: silence, then two notes from rest in block 12.
    std::vector<Timed> score = threeNotesInChunk0();
    const auto later = 12 * static_cast<base::SamplePosition>(kOffGridBlock) + 100;
    score.push_back({later, events::Event::makeNoteOn(0, note(50, 0, 5), 0.8f)});
    score.push_back({later, events::Event::makeNoteOn(0, note(57, 0, 6), 0.6f)});
    constexpr int kBlocks = 16;
    LatePlan heldOn;
    heldOn.rendered = 0b0011u;
    heldOn.letGoAfter = kStalledBlock + 2;
    heldOn.resetAfter = kStalledBlock;
    LatePlan letGo = heldOn;
    letGo.letGoAfter = kStalledBlock;
    LatePlan none;
    none.abandon = false;
    none.resetAfter = kStalledBlock;
    const HeldRun held = renderLatePlan(heldOn, score, kBlocks);
    const HeldRun prompt = renderLatePlan(letGo, score, kBlocks);
    const HeldRun reference = renderLatePlan(none, score, kBlocks);
    KEEL_REQUIRE(held.configured && prompt.configured && reference.configured);
    KEEL_REQUIRE(held.pushed && prompt.pushed && reference.pushed);
    KEEL_REQUIRE(!held.gateFailed && !prompt.gateFailed);
    const base::Frames back = (kStalledBlock + 1) * kOffGridBlock;
    const base::Frames end = kBlocks * kOffGridBlock;
    std::printf("reset while held: the reset %s; held through blocks 7 and 8, %zu samples from block 7 "
                "differ from a synth reset without losing a job (%llu held blocks); let go before block 7, "
                "%zu (%llu); peak after the reset %.3g\n",
                sameJob(held.prints[kStalledBlock], held.atAbandon) ? "touched nothing of the job"
                                                                    : "changed the job",
                differencesIn(held.output, reference.output, back, end),
                static_cast<unsigned long long>(held.stats.heldBlocks),
                differencesIn(prompt.output, reference.output, back, end),
                static_cast<unsigned long long>(prompt.stats.heldBlocks),
                static_cast<double>(peakIn(reference.output, back, end)));
    KEEL_CHECK(sameJob(held.prints[kStalledBlock], held.atAbandon));
    KEEL_CHECK(sameJob(held.prints[kStalledBlock + 2], held.atAbandon));
    KEEL_CHECK(sameJob(prompt.prints[kStalledBlock], prompt.atAbandon));
    KEEL_CHECK_EQ(held.stats.heldBlocks, std::uint64_t{2});
    KEEL_CHECK_EQ(prompt.stats.heldBlocks, std::uint64_t{0});
    KEEL_CHECK_EQ(held.stats.reclaims, std::uint64_t{1});
    KEEL_CHECK_EQ(prompt.stats.reclaims, std::uint64_t{1});
    KEEL_CHECK(peakIn(reference.output, back, end) > 0.01f); // the notes after the reset sound
    KEEL_CHECK_EQ(differencesIn(held.output, reference.output, back, end), std::size_t{0});
    KEEL_CHECK_EQ(differencesIn(prompt.output, reference.output, back, end), std::size_t{0});
}
