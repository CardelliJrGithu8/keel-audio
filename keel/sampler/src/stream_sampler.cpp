#include <keel/base/rt_guard.hpp>
#include <keel/dsp/rate_converter.hpp>
#include <keel/sampler/stream_sampler.hpp>
#include <keel/voices/allocator.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <new>
#include <numeric>

namespace keel::sampler {
namespace {
using base::BaseError;
using base::baseError;
constexpr audiofile::Info kEmptyInfo{};

void silence(audio::View<float> output) noexcept {
    if (output.numFrames() != 0) {
        for (uint32_t c = 0; c < output.numChannels(); ++c) {
            std::fill_n(output.data(c), output.numFrames(), 0.0f);
        }
    }
}

bool selects(const events::NoteId& scope, const events::NoteId& note) noexcept {
    if (scope.id >= 0 && note.id >= 0) {
        return scope.id == note.id;
    }
    return (scope.port == -1 || scope.port == note.port) &&
           (scope.channel == -1 || scope.channel == note.channel) &&
           (scope.key == -1 || scope.key == note.key);
}

void merge(RenderResult& result, const audiofile::WaveCacheRead& read) noexcept {
    result.missingVoiceFrames += read.missingFrames;
    result.missingSourceFrames += read.missingFrames;
    if (!result.error.isSet()) {
        result.error = read.error;
    }
}
} // namespace

struct StreamSampler::Impl {
    struct Voice {
        uint64_t position = 0;
        uint64_t anchor = 0;
        uint64_t feedCursor = 0;
        uint32_t region = 0;
        uint32_t attackAge = 0;
        uint32_t releaseAge = 0;
        uint32_t releaseFrames =
            0; ///< the length of the release in progress: a note-off's, or a steal's fade
        float velocity = 0;
        float releaseStart = 0;
        bool releasing = false;
        /// The note that took this slot while its voice was still sounding (Config::stealFadeFrames):
        /// it starts when the voice has faded, in endVoice().
        bool pending = false;
        uint32_t pendingRegion = 0;
        float pendingVelocity = 0;
    };
    Config config;
    audiofile::Info info;
    audiofile::WavePageCache cache;
    audio::Buffer<float> scratch;
    static constexpr uint32_t kFeedFrames = 256;
    static constexpr uint32_t kHistoryMask = 2047;
    struct RateHistory {
        std::array<uint64_t, kHistoryMask + 1> missingPrefix{};
        uint64_t missing = 0;
    };
    audio::Buffer<float> rateInput;
    audio::Buffer<float> crossfadeInput;
    std::array<dsp::RateConversionPlan, 128> ratePlans;
    std::array<int16_t, 128> rateIndex{};
    uint32_t planCount = 0;
    uint64_t rateBytes = 0;
    std::unique_ptr<dsp::RateConverter<float>[]> converters;
    std::unique_ptr<RateHistory[]> rateHistory;
    voices::Allocator allocator;
    std::array<Voice, voices::kMaxVoices> voices{};
    std::array<Region, 128> regions{};
    std::array<int16_t, 128> byKey{};
    uint64_t dropped = 0;
    uint64_t bytes = 0;

    dsp::RateConverter<float>& converter(uint32_t slot, uint32_t channel = 0) noexcept {
        return converters[slot * info.channels + channel];
    }
    base::Status prepareRates(const base::NonRealtime& nrt, uint32_t regionCount) noexcept {
        rateIndex.fill(-1);
        if (config.enableRateConversion &&
            (config.sampleRate > 1e9 || std::floor(config.sampleRate) != config.sampleRate)) {
            return baseError(BaseError::Unsupported, "sampler output rate must be integer Hz through 1e9");
        }
        for (uint32_t r = 0; r < regionCount; ++r) {
            const auto& region = regions[r];
            if (region.pitchNumerator == 0 || region.pitchNumerator > 65536 || region.pitchDenominator == 0 ||
                region.pitchDenominator > 65536) {
                return baseError(BaseError::InvalidArgument, "invalid region pitch ratio");
            }
            if (!config.enableRateConversion) {
                if (region.pitchNumerator != region.pitchDenominator) {
                    return baseError(BaseError::Unsupported, "region pitch requires rate conversion");
                }
                continue;
            }
            const uint64_t in = static_cast<uint64_t>(info.sampleRate) * region.pitchNumerator;
            const uint64_t out = static_cast<uint64_t>(config.sampleRate) * region.pitchDenominator;
            const uint64_t divisor = std::gcd(in, out);
            const uint64_t source = in / divisor, destination = out / divisor;
            if (source == destination) {
                continue;
            } // Preserve exact unity-step sampling, including old users.
            if (source > 1000000000 || destination > 1000000000 || source > destination * 8 ||
                destination > source * 8) {
                return baseError(BaseError::Unsupported,
                                 "combined sampler rate/pitch exceeds supported ratio");
            }
            uint32_t index = 0;
            while (index < planCount &&
                   (ratePlans[index].inputRate() != source || ratePlans[index].outputRate() != destination)) {
                ++index;
            }
            if (index == planCount) {
                KEEL_TRY(ratePlans[index].prepare(nrt, static_cast<uint32_t>(source),
                                                  static_cast<uint32_t>(destination),
                                                  config.maxRateTableBytes - rateBytes));
                rateBytes += ratePlans[index].tableBytes();
                if (ratePlans[index].taps() + kFeedFrames + 1 > kHistoryMask + 1) {
                    return baseError(BaseError::Unsupported,
                                     "sampler missing-source history is too small for rate plan");
                }
                ++planCount;
            }
            rateIndex[r] = static_cast<int16_t>(index);
        }
        if (planCount == 0) {
            return {};
        }
        const uint64_t states = uint64_t{config.voices} * info.channels;
        const uint64_t stateBytes =
            states * sizeof(dsp::RateConverter<float>) + uint64_t{config.voices} * sizeof(RateHistory);
        if (stateBytes > config.maxRateStateBytes) {
            return baseError(BaseError::Capacity, "sampler rate state exceeds budget");
        }
        converters.reset(new (std::nothrow) dsp::RateConverter<float>[static_cast<size_t>(states)]);
        rateHistory.reset(new (std::nothrow) RateHistory[config.voices]);
        if (!converters || !rateHistory) {
            return baseError(BaseError::OutOfMemory, "sampler rate state allocation failed");
        }
        rateBytes += stateBytes;
        return {};
    }
    void startRate(uint32_t slot, uint64_t anchor) noexcept {
        auto& v = voices[slot];
        v.anchor = anchor;
        v.position = anchor;
        v.feedCursor = anchor;
        const int16_t index = rateIndex[v.region];
        if (index < 0) {
            return;
        }
        rateHistory[slot].missing = 0;
        for (uint32_t c = 0; c < info.channels; ++c) {
            (void)converter(slot, c).restart(ratePlans[static_cast<std::size_t>(index)]);
        }
    }
    static uint64_t advance(const Region& region, uint64_t anchor, uint64_t relative) noexcept {
        const uint64_t first = region.end - anchor;
        if (!region.loop || relative < first) {
            return anchor + std::min(relative, first);
        }
        const uint64_t resume = region.begin + region.loopCrossfadeFrames;
        return resume + (relative - first) % (region.end - resume);
    }
    uint64_t neededSource(uint32_t slot, uint32_t outputFrames) noexcept {
        const auto& stream = converter(slot);
        const auto& plan = ratePlans[static_cast<std::size_t>(rateIndex[voices[slot].region])];
        const uint64_t last = stream.nextInputFrame() + (uint64_t{stream.phaseNumerator()} +
                                                         uint64_t{outputFrames - 1} * plan.inputRate()) /
                                                            plan.outputRate();
        const uint64_t end = last + plan.lookaheadInputFrames() + 1;
        return end > stream.inputFrames() ? end - stream.inputFrames() : 0;
    }

    float gain(const Voice& v) const noexcept {
        if (v.releasing) {
            return v.releaseStart *
                   (static_cast<float>(v.releaseFrames - v.releaseAge) / static_cast<float>(v.releaseFrames));
        }
        const float attack = config.attackFrames == 0
                                 ? 1.0f
                                 : static_cast<float>(v.attackAge) / static_cast<float>(config.attackFrames);
        return v.velocity * regions[v.region].gain * attack;
    }

    /// Starts a release of `frames` (at least 1) from the gain the voice has now.
    void beginRelease(Voice& v, uint32_t frames) noexcept {
        v.releaseStart = gain(v);
        v.releasing = true;
        v.releaseAge = 0;
        v.releaseFrames = frames;
    }

    /// Starts a note in `slot` from its region's first frame.
    void startNote(uint32_t slot, uint32_t region, float velocity) noexcept {
        auto& v = voices[slot];
        v = Voice{};
        v.region = region;
        v.position = regions[region].begin;
        v.velocity = velocity;
        startRate(slot, v.position);
        (void)cache.request(v.position);
    }

    /// The voice in `slot` has ended: its release ran out, or its source did. The note that took the
    /// slot while it was fading starts here, at this frame; with none waiting the slot is free.
    void endVoice(uint32_t slot) noexcept {
        const Voice& v = voices[slot];
        if (v.pending) {
            startNote(slot, v.pendingRegion, v.pendingVelocity);
        } else {
            allocator.release(slot);
        }
    }

    void release(const events::NoteId& scope) noexcept {
        allocator.releaseAll(scope, [&](uint32_t slot) noexcept {
            auto& v = voices[slot];
            if (v.pending) {
                // The note was waiting for this slot to fade and is released before its turn: it
                // never sounds. The fade in progress runs out and frees the slot.
                v.pending = false;
                return;
            }
            if (config.releaseFrames == 0) {
                allocator.release(slot);
                return;
            }
            beginRelease(v, config.releaseFrames);
        });
    }

    void event(const events::Event& event) noexcept {
        if (event.kind == events::EventKind::NoteOn) {
            const auto& on = event.noteOn;
            if (on.note.key < 0 || on.note.key > 127 || on.note.id < -1 || on.note.port < -1 ||
                on.note.channel < -1 || on.note.channel > 15 || !std::isfinite(on.velocity) ||
                on.velocity < 0 || on.velocity > 1) {
                ++dropped;
                return;
            }
            if (on.velocity == 0) {
                release(on.note);
                return;
            }
            const int16_t region = byKey[static_cast<std::size_t>(on.note.key)];
            if (region < 0) {
                ++dropped;
                return;
            }
            uint64_t sounding = 0; // the slots that hold a voice before the allocator chooses one
            static_assert(voices::kMaxVoices <= 64, "the mask of sounding slots holds one bit per voice");
            if (config.stealFadeFrames != 0) {
                for (uint32_t s = 0; s < config.voices; ++s) {
                    sounding |= allocator.isFree(s) ? uint64_t{0} : uint64_t{1} << s;
                }
            }
            const auto slot = allocator.noteOn(on.note);
            if (slot == voices::Allocator::kNone) {
                ++dropped;
                return;
            }
            if (((sounding >> slot) & 1u) != 0) {
                // The slot still sounds: a steal, or the same note again. Its voice fades from where it
                // is and this note waits for the fade's end (endVoice), instead of the cut in one sample
                // that a new voice in the slot was until 2026-11-13. A voice already nearer its end than
                // the fade keeps the release it has; a note already waiting gives way to this one.
                auto& v = voices[slot];
                if (!v.releasing || v.releaseFrames - v.releaseAge > config.stealFadeFrames) {
                    beginRelease(v, config.stealFadeFrames);
                }
                v.pending = true;
                v.pendingRegion = static_cast<uint32_t>(region);
                v.pendingVelocity = on.velocity;
                (void)cache.request(regions[v.pendingRegion].begin);
                return;
            }
            startNote(slot, static_cast<uint32_t>(region), on.velocity);
        } else if (event.kind == events::EventKind::NoteOff) {
            release(event.noteOff.note);
        } else if (event.kind == events::EventKind::NoteChoke) {
            for (uint32_t slot = 0; slot < config.voices; ++slot) {
                if (!allocator.isFree(slot) && selects(event.noteRef.note, allocator.note(slot))) {
                    allocator.release(slot);
                }
            }
        }
    }

    template <bool Offline>
    void readSource(const base::NonRealtime* nrt, uint64_t first, audio::View<float> output,
                    RenderResult& result) noexcept {
        if constexpr (!Offline) {
            (void)nrt;
            merge(result, cache.read(first, output));
        } else {
            // Single-thread offline ownership: drain pending requests, then prepare just the page
            // being consumed. Even one slot suffices for many widely-separated voice cursors.
            uint32_t at = 0;
            while (at < output.numFrames()) {
                const uint32_t offset = static_cast<uint32_t>(first % config.cache.reader.maxReadFrames);
                const uint32_t count =
                    std::min(output.numFrames() - at, config.cache.reader.maxReadFrames - offset);
                (void)cache.service(*nrt, config.cache.pages);
                if (!cache.request(first)) {
                    silence(output.slice(at, count));
                    result.missingVoiceFrames += count;
                    result.missingSourceFrames += count;
                    if (!result.error.isSet()) {
                        result.error = baseError(BaseError::Busy, "offline cache ownership is not exclusive");
                    }
                } else {
                    (void)cache.service(*nrt, config.cache.pages);
                    merge(result, cache.read(first, output.slice(at, count)));
                }
                at += count;
                first += count;
            }
        }
    }

    template <bool Offline>
    void readRegion(const base::NonRealtime* nrt, const Region& region, uint64_t first,
                    audio::View<float> output, RenderResult& result) noexcept {
        if (region.loopCrossfadeFrames == 0 || first < region.end - region.loopCrossfadeFrames) {
            readSource<Offline>(nrt, first, output, result);
            return;
        }
        // sourceChunk keeps each branch within one physical page. A branch is entirely hit/miss,
        // even if the worker publishes between reads. Copy the tail before requesting the head;
        // offline rendering therefore works with a one-slot cache and no escaping page lease.
        const uint64_t offset = first - (region.end - region.loopCrossfadeFrames);
        auto head = crossfadeInput.view(output.numFrames());
        RenderResult tailRead, headRead;
        readSource<Offline>(nrt, first, output, tailRead);
        readSource<Offline>(nrt, region.begin + offset, head, headRead);
        result.missingSourceFrames += tailRead.missingSourceFrames + headRead.missingSourceFrames;
        if (tailRead.missingSourceFrames != 0 || headRead.missingSourceFrames != 0) {
            result.missingVoiceFrames += output.numFrames();
        }
        if (!result.error.isSet()) {
            result.error = tailRead.error.isSet() ? tailRead.error : headRead.error;
        }
        for (uint32_t f = 0; f < output.numFrames(); ++f) {
            const float alpha =
                static_cast<float>(offset + f + 1) / static_cast<float>(region.loopCrossfadeFrames);
            for (uint32_t c = 0; c < info.channels; ++c) {
                output.at(c, f) = (1.0f - alpha) * output.at(c, f) + alpha * head.at(c, f);
            }
        }
    }

    uint32_t sourceChunk(const Region& region, uint64_t first, uint32_t capacity) const noexcept {
        uint64_t count = std::min<uint64_t>(capacity, region.end - first);
        count =
            std::min(count, config.cache.reader.maxReadFrames - first % config.cache.reader.maxReadFrames);
        if (region.loopCrossfadeFrames != 0) {
            count = std::min<uint64_t>(count, kFeedFrames);
            const uint64_t fadeStart = region.end - region.loopCrossfadeFrames;
            if (first < fadeStart) {
                count = std::min(count, fadeStart - first);
            } else {
                const uint64_t head = region.begin + first - fadeStart;
                count = std::min(count, config.cache.reader.maxReadFrames -
                                            head % config.cache.reader.maxReadFrames);
            }
        }
        return static_cast<uint32_t>(count);
    }

    /// Renders the voice in `slot` into `output` and returns the frames it rendered: all of them, or
    /// fewer when the voice ended. A voice that ends hands its slot to the note waiting for it, if one
    /// is (endVoice); the caller goes on with that note from the frame returned.
    template <bool Offline>
    uint32_t renderRate(const base::NonRealtime* nrt, uint32_t slot, audio::View<float> output,
                        RenderResult& result) noexcept {
        auto& v = voices[slot];
        const auto& region = regions[v.region];
        const auto& plan = ratePlans[static_cast<std::size_t>(rateIndex[v.region])];
        auto& history = rateHistory[slot];
        const uint32_t limit =
            v.releasing ? std::min(output.numFrames(), v.releaseFrames - v.releaseAge) : output.numFrames();
        uint32_t at = 0;
        while (at < limit) {
            const uint32_t capacity = limit - at;
            const uint64_t position = converter(slot).nextInputFrame();
            const uint32_t fraction = converter(slot).phaseNumerator();
            const uint64_t received = converter(slot).inputFrames();
            const bool eof = !region.loop && v.feedCursor == region.end;
            const uint64_t needed = neededSource(slot, capacity);
            uint32_t feed = 0;
            if (!eof && needed != 0) {
                feed = sourceChunk(region, v.feedCursor,
                                   static_cast<uint32_t>(std::min<uint64_t>(needed, kFeedFrames)));
                if (feed > dsp::RateConversionPlan::kMaxInputFrames - received) {
                    if (!result.error.isSet()) {
                        result.error = baseError(BaseError::Capacity, "pitched sampler stream limit");
                    }
                    allocator.release(slot);
                    return at;
                }
                RenderResult read;
                readRegion<Offline>(nrt, region, v.feedCursor, rateInput.view(feed), read);
                result.missingSourceFrames += read.missingSourceFrames;
                if (!result.error.isSet()) {
                    result.error = read.error;
                }
                // Each branch stays within one page. Count their union once in the FIR history.
                for (uint32_t f = 0; f < feed; ++f) {
                    if (read.missingSourceFrames != 0) {
                        ++history.missing;
                    }
                    history.missingPrefix[(received + f) & kHistoryMask] = history.missing;
                }
            }
            dsp::RateConversionResult converted;
            for (uint32_t c = 0; c < info.channels; ++c) {
                auto destination = scratch.view(capacity).channel(c);
                const auto next =
                    eof ? converter(slot, c).flush(destination)
                        : converter(slot, c).process(rateInput.view(feed).channel(c), destination);
                if (next.error.isSet()) {
                    if (!result.error.isSet()) {
                        result.error = next.error;
                    }
                    allocator.release(slot);
                    return at;
                }
                if (c != 0 && (next.consumed != converted.consumed || next.produced != converted.produced ||
                               next.finished != converted.finished)) {
                    if (!result.error.isSet()) {
                        result.error = baseError(BaseError::Corrupt, "sampler channel rate clocks disagree");
                    }
                    allocator.release(slot);
                    return at;
                }
                converted = next;
            }
            // neededSource limits this feed to the last requested output's required lookahead.
            // Consequently no input is left over, even when output capacity is only one frame.
            if (converted.consumed != feed ||
                (!converted.finished && converted.consumed == 0 && converted.produced == 0)) {
                if (!result.error.isSet()) {
                    result.error = baseError(BaseError::Corrupt, "sampler rate conversion made no progress");
                }
                allocator.release(slot);
                return at;
            }
            v.feedCursor = advance(region, v.feedCursor, converted.consumed);
            for (uint32_t f = 0; f < converted.produced; ++f) {
                const uint64_t center =
                    position + (uint64_t{fraction} + uint64_t{f} * plan.inputRate()) / plan.outputRate();
                const uint64_t begin =
                    center > plan.lookaheadInputFrames() ? center - plan.lookaheadInputFrames() : 0;
                const uint64_t end =
                    std::min(converter(slot).inputFrames(), center + plan.lookaheadInputFrames() + 1);
                const uint64_t before = begin == 0 ? 0 : history.missingPrefix[(begin - 1) & kHistoryMask];
                const uint64_t after = end == 0 ? 0 : history.missingPrefix[(end - 1) & kHistoryMask];
                if (after != before) {
                    ++result.missingVoiceFrames;
                }
                const float amplitude = gain(v);
                for (uint32_t c = 0; c < info.channels; ++c) {
                    output.at(c, at + f) += scratch.view(capacity).at(c, f) * amplitude;
                }
                if (v.releasing) {
                    ++v.releaseAge;
                } else if (v.attackAge < config.attackFrames) {
                    ++v.attackAge;
                }
            }
            at += converted.produced;
            v.position = advance(region, v.anchor, converter(slot).nextInputFrame());
            if (converted.finished || (v.releasing && v.releaseAge == v.releaseFrames)) {
                endVoice(slot);
                return at;
            }
        }
        return at;
    }

    /// As renderRate, for a voice at its file's own rate.
    template <bool Offline>
    uint32_t renderUnity(const base::NonRealtime* nrt, uint32_t slot, audio::View<float> output,
                         RenderResult& result) noexcept {
        auto& v = voices[slot];
        uint32_t at = 0;
        while (at < output.numFrames()) {
            const auto& region = regions[v.region];
            uint32_t count =
                static_cast<uint32_t>(std::min<uint64_t>(output.numFrames() - at, region.end - v.position));
            if (v.releasing) {
                count = std::min(count, v.releaseFrames - v.releaseAge);
            }
            if (region.loopCrossfadeFrames != 0) {
                count = sourceChunk(region, v.position, count);
            }
            auto samples = scratch.view(count);
            readRegion<Offline>(nrt, region, v.position, samples, result);
            for (uint32_t f = 0; f < count; ++f) {
                const float amplitude = gain(v);
                for (uint32_t c = 0; c < output.numChannels(); ++c) {
                    output.at(c, at + f) += samples.at(c, f) * amplitude;
                }
                if (v.releasing) {
                    ++v.releaseAge;
                } else if (v.attackAge < config.attackFrames) {
                    ++v.attackAge;
                }
            }
            at += count;
            v.position = advance(region, v.position, count);
            if ((v.releasing && v.releaseAge == v.releaseFrames) || v.position == region.end) {
                endVoice(slot);
                return at;
            }
        }
        return at;
    }

    template <bool Offline>
    void render(const base::NonRealtime* nrt, audio::View<float> output, RenderResult& result) noexcept {
        for (uint32_t slot = 0; slot < config.voices; ++slot) {
            // Until the segment is full or the slot is free: a voice that ends inside the segment may
            // hand the slot to a note that was waiting for it, which starts at that very frame - so
            // where a note starts never depends on where the host cut the block.
            uint32_t at = 0;
            uint32_t idle = 0;
            while (at < output.numFrames() && !allocator.isFree(slot)) {
                const audio::View<float> rest = output.slice(at, output.numFrames() - at);
                const uint32_t rendered = rateIndex[voices[slot].region] >= 0
                                              ? renderRate<Offline>(nrt, slot, rest, result)
                                              : renderUnity<Offline>(nrt, slot, rest, result);
                at += rendered;
                // A voice may end on no frame at all and hand its slot on; twice in a row is no
                // progress, and the audio thread does not wait here for any.
                idle = rendered == 0 ? idle + 1 : 0;
                if (idle > 1) {
                    break;
                }
            }
        }
    }

    template <bool Offline>
    RenderResult process(const base::NonRealtime* nrt, audio::View<float> output,
                         std::span<const events::Event> input) noexcept {
        silence(output);
        RenderResult result;
        if (output.numChannels() != info.channels || output.numFrames() > config.maxBlockFrames ||
            input.size() > config.maxEvents) {
            result.error =
                baseError(BaseError::InvalidArgument, "sampler block exceeds prepared shape or event limit");
            return result;
        }
        uint32_t previous = 0;
        for (const auto& e : input) {
            if (e.frame < previous || e.frame > output.numFrames()) {
                result.error = baseError(BaseError::InvalidArgument,
                                         "sampler events must be sorted and inside the block");
                return result;
            }
            previous = e.frame;
        }
        uint32_t at = 0;
        for (const auto& e : input) {
            render<Offline>(nrt, output.slice(at, e.frame - at), result);
            event(e);
            at = e.frame;
        }
        render<Offline>(nrt, output.slice(at, output.numFrames() - at), result);
        return result;
    }

    bool requestRange(uint64_t first, uint64_t count) noexcept {
        bool accepted = true;
        while (count != 0) {
            accepted = cache.request(first) && accepted;
            const uint64_t take = std::min<uint64_t>(count, config.cache.reader.maxReadFrames -
                                                                first % config.cache.reader.maxReadFrames);
            first += take;
            count -= take;
        }
        return accepted;
    }
    bool requestRegionRange(const Region& region, uint64_t first, uint64_t count) noexcept {
        bool accepted = requestRange(first, count);
        const uint64_t fadeStart = region.end - region.loopCrossfadeFrames;
        if (region.loopCrossfadeFrames != 0 && first + count > fadeStart) {
            const uint64_t overlap = std::max(first, fadeStart);
            accepted = requestRange(region.begin + overlap - fadeStart, first + count - overlap) && accepted;
        }
        return accepted;
    }
};

StreamSampler::StreamSampler() noexcept = default;
StreamSampler::~StreamSampler() noexcept = default;
StreamSampler::StreamSampler(StreamSampler&&) noexcept = default;
StreamSampler& StreamSampler::operator=(StreamSampler&&) noexcept = default;

base::Status StreamSampler::prepare(const base::NonRealtime& nrt, const char* path, Config config,
                                    std::span<const Region> regions) noexcept {
    base::guard::check(base::guard::Violation::FileIo);
    if (!std::isfinite(config.sampleRate) || config.sampleRate <= 0 || config.voices == 0 ||
        config.voices > voices::kMaxVoices || config.maxBlockFrames == 0 || config.maxBlockFrames > 65536 ||
        config.maxEvents == 0 || config.maxEvents > 16384 || config.attackFrames > (1u << 24) ||
        config.releaseFrames > (1u << 24) || config.stealFadeFrames > (1u << 24) || regions.size() > 128) {
        return baseError(BaseError::InvalidArgument, "invalid sampler configuration");
    }
    // A ramp given in seconds replaces its frame count: at least one frame, so that a time above
    // zero never means "immediate", and no more than the frame counts' own limit.
    for (const auto& [seconds, frames] :
         {std::pair<double, uint32_t*>{config.attackSeconds, &config.attackFrames},
          std::pair<double, uint32_t*>{config.releaseSeconds, &config.releaseFrames},
          std::pair<double, uint32_t*>{config.stealFadeSeconds, &config.stealFadeFrames}}) {
        if (!std::isfinite(seconds) || seconds < 0) {
            return baseError(BaseError::InvalidArgument, "invalid sampler ramp time");
        }
        if (seconds > 0) {
            const double exact = std::floor(seconds * config.sampleRate + 0.5);
            if (exact > static_cast<double>(1u << 24)) {
                return baseError(BaseError::InvalidArgument, "sampler ramp time is longer than 1<<24 frames");
            }
            *frames = exact < 1.0 ? 1u : static_cast<uint32_t>(exact);
        }
    }
    auto p = std::unique_ptr<Impl>(new (std::nothrow) Impl);
    if (!p) {
        return baseError(BaseError::OutOfMemory, "sampler state allocation failed");
    }
    KEEL_TRY(p->cache.prepare(nrt, path, config.cache));
    p->config = config;
    p->info = p->cache.info();
    if (!config.enableRateConversion && p->info.sampleRate != config.sampleRate) {
        return baseError(BaseError::Unsupported,
                         "sampler requires the file's native sample rate unless conversion is enabled");
    }
    Region whole;
    if (regions.empty()) {
        regions = {&whole, 1};
    }
    p->byKey.fill(-1);
    bool crossfades = false;
    for (uint32_t i = 0; i < regions.size(); ++i) {
        Region region = regions[i];
        if (region.end == 0) {
            region.end = p->info.frames;
        }
        if (region.key < 0 || region.key > 127 || region.begin >= region.end || region.end > p->info.frames ||
            !std::isfinite(region.gain) || region.gain < 0 || region.gain > 4) {
            return baseError(BaseError::InvalidArgument, "invalid sampler region");
        }
        if (region.loopCrossfadeFrames != 0 &&
            (!region.loop || region.loopCrossfadeFrames > (region.end - region.begin) / 2)) {
            return baseError(BaseError::InvalidArgument,
                             "crossfade requires a loop at least twice its length");
        }
        crossfades = crossfades || region.loopCrossfadeFrames != 0;
        const auto key = static_cast<uint32_t>(region.key);
        if (p->byKey[key] >= 0) {
            return baseError(BaseError::InvalidArgument, "duplicate sampler region key");
        }
        p->byKey[key] = static_cast<int16_t>(i);
        p->regions[i] = region;
    }
    KEEL_TRY(p->prepareRates(nrt, static_cast<uint32_t>(regions.size())));
    const uint64_t scratchBytes =
        base::alignUp(sizeof(float*) * p->info.channels, audio::Buffer<float>::kAlignment) +
        base::alignUp(config.maxBlockFrames, audio::Buffer<float>::kAlignment / sizeof(float)) *
            uint64_t{p->info.channels} * sizeof(float);
    const uint64_t inputBytes =
        p->planCount == 0
            ? 0
            : base::alignUp(sizeof(float*) * p->info.channels, audio::Buffer<float>::kAlignment) +
                  uint64_t{Impl::kFeedFrames} * p->info.channels * sizeof(float);
    const uint64_t crossfadeBytes =
        crossfades ? base::alignUp(sizeof(float*) * p->info.channels, audio::Buffer<float>::kAlignment) +
                         uint64_t{Impl::kFeedFrames} * p->info.channels * sizeof(float)
                   : 0;
    if (scratchBytes + inputBytes + crossfadeBytes > config.maxScratchBytes) {
        return baseError(BaseError::Capacity, "sampler scratch limit exceeded");
    }
    p->scratch = audio::Buffer<float>(nrt, p->info.channels, config.maxBlockFrames);
    if (!p->scratch.valid()) {
        return baseError(BaseError::OutOfMemory, "sampler scratch allocation failed");
    }
    if (p->planCount != 0) {
        p->rateInput = audio::Buffer<float>(nrt, p->info.channels, Impl::kFeedFrames);
        if (!p->rateInput.valid()) {
            return baseError(BaseError::OutOfMemory, "sampler rate input allocation failed");
        }
    }
    if (crossfades) {
        p->crossfadeInput = audio::Buffer<float>(nrt, p->info.channels, Impl::kFeedFrames);
        if (!p->crossfadeInput.valid()) {
            return baseError(BaseError::OutOfMemory, "sampler crossfade allocation failed");
        }
    }
    p->bytes =
        p->cache.bufferBytes() + p->scratch.footprintBytes() + p->rateBytes + inputBytes + crossfadeBytes;
    p->allocator.configure(config.voices,
                           config.stealOldest ? voices::StealPolicy::Oldest : voices::StealPolicy::None);
    impl_ = std::move(p);
    return {};
}

void StreamSampler::reset() noexcept KEEL_RT {
    if (!impl_) {
        return;
    }
    impl_->allocator.configure(impl_->config.voices, impl_->config.stealOldest ? voices::StealPolicy::Oldest
                                                                               : voices::StealPolicy::None);
    impl_->voices.fill(Impl::Voice{});
    impl_->dropped = 0;
}

RenderResult StreamSampler::process(audio::View<float> output,
                                    std::span<const events::Event> input) noexcept KEEL_RT {
    if (!impl_) {
        silence(output);
        return {0, baseError(BaseError::NotPrepared, "sampler is not prepared")};
    }
    return impl_->process<false>(nullptr, output, input);
}

RenderResult StreamSampler::processOffline(const base::NonRealtime& nrt, audio::View<float> output,
                                           std::span<const events::Event> input) noexcept {
    base::guard::check(base::guard::Violation::FileIo);
    if (!impl_) {
        silence(output);
        return {0, baseError(BaseError::NotPrepared, "sampler is not prepared")};
    }
    return impl_->process<true>(&nrt, output, input);
}

bool StreamSampler::prefetch() noexcept KEEL_RT {
    if (!impl_) {
        return false;
    }
    auto& p = *impl_;
    bool accepted = true;
    for (uint32_t slot = 0; slot < p.config.voices; ++slot) {
        if (p.allocator.isFree(slot)) {
            continue;
        }
        const auto& v = p.voices[slot];
        const auto& region = p.regions[v.region];
        if (v.pending) {
            // The note waiting for this slot starts inside the coming block: its first frames too.
            const auto& next = p.regions[v.pendingRegion];
            accepted =
                p.requestRegionRange(next, next.begin,
                                     std::min<uint64_t>(p.config.maxBlockFrames, next.end - next.begin)) &&
                accepted;
        }
        const uint64_t horizon = v.releasing
                                     ? std::min(p.config.maxBlockFrames, v.releaseFrames - v.releaseAge)
                                     : p.config.maxBlockFrames;
        const bool pitched = p.rateIndex[v.region] >= 0;
        const uint64_t frames = pitched ? p.neededSource(slot, static_cast<uint32_t>(horizon)) : horizon;
        const uint64_t cursor = pitched ? v.feedCursor : v.position;
        const uint64_t first = std::min<uint64_t>(frames, region.end - cursor);
        accepted = p.requestRegionRange(region, cursor, first) && accepted;
        if (region.loop && frames > first) {
            const uint64_t resume = region.begin + region.loopCrossfadeFrames;
            accepted = p.requestRegionRange(region, resume, std::min(frames - first, region.end - resume)) &&
                       accepted;
        }
    }
    return accepted;
}

uint32_t StreamSampler::service(const base::NonRealtime& nrt, uint32_t maxPages) noexcept {
    base::guard::check(base::guard::Violation::FileIo);
    return impl_ ? impl_->cache.service(nrt, maxPages) : 0;
}

bool StreamSampler::seekVoice(uint32_t slot, uint64_t sourceFrame) noexcept KEEL_RT {
    if (!impl_ || slot >= impl_->config.voices || impl_->allocator.isFree(slot)) {
        return false;
    }
    auto& v = impl_->voices[slot];
    const auto& region = impl_->regions[v.region];
    if (sourceFrame < region.begin || sourceFrame >= region.end) {
        return false;
    }
    impl_->startRate(slot, sourceFrame);
    (void)impl_->cache.request(sourceFrame);
    return true;
}

VoiceState StreamSampler::voice(uint32_t slot) const noexcept KEEL_RT {
    if (!impl_ || slot >= impl_->config.voices || impl_->allocator.isFree(slot)) {
        return {};
    }
    const bool pitched = impl_->rateIndex[impl_->voices[slot].region] >= 0;
    const auto* plan =
        pitched ? &impl_->ratePlans[static_cast<std::size_t>(impl_->rateIndex[impl_->voices[slot].region])]
                : nullptr;
    return {true,
            impl_->allocator.isReleasing(slot),
            impl_->allocator.note(slot),
            impl_->voices[slot].position,
            pitched ? impl_->converter(slot).phaseNumerator() : 0,
            plan ? plan->outputRate() : 1};
}
uint32_t StreamSampler::activeVoices() const noexcept KEEL_RT {
    return impl_ ? impl_->allocator.activeCount() : 0;
}
uint64_t StreamSampler::steals() const noexcept KEEL_RT {
    return impl_ ? impl_->allocator.steals() : 0;
}
uint64_t StreamSampler::droppedNotes() const noexcept KEEL_RT {
    return impl_ ? impl_->dropped : 0;
}
uint64_t StreamSampler::bufferBytes() const noexcept KEEL_RT {
    return impl_ ? impl_->bytes : 0;
}
const audiofile::Info& StreamSampler::info() const noexcept KEEL_RT {
    return impl_ ? impl_->info : kEmptyInfo;
}

} // namespace keel::sampler
