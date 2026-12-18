#include <keel/render/renderer.hpp>

#include <keel/audio/buffer.hpp>
#include <keel/base/clock.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/events/stream.hpp>
#include <keel/rt/scope.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <sstream>
#include <vector>

namespace keel::render {
namespace {

std::atomic<std::uint64_t> gViolations{0};

void countViolation(const base::guard::Report& report) noexcept KEEL_RT {
    static_cast<void>(report);
    gViolations.fetch_add(1, std::memory_order_relaxed);
}

/// Installs a counting guard handler for the duration of a render (the default handler aborts).
struct ViolationCounter {
    explicit ViolationCounter(bool enabled) : enabled_(enabled) {
        if (enabled_) {
            base::guard::setHandler(&countViolation);
        }
    }
    ~ViolationCounter() {
        if (enabled_) {
            base::guard::setHandler(nullptr);
        }
    }
    ViolationCounter(const ViolationCounter&) = delete;
    ViolationCounter& operator=(const ViolationCounter&) = delete;

private:
    bool enabled_;
};

/// Nearest rank, index ceil(fraction n) - 1: for 0.99 that is the last index for every n up to 99,
/// so a short render's p99 is its worst block (BlockStats::p99Micros says so, describe() marks it).
double percentile(const std::vector<double>& sorted, double fraction) {
    if (sorted.empty()) {
        return 0.0;
    }
    const double rank = std::ceil(fraction * static_cast<double>(sorted.size()));
    std::size_t index = rank <= 1.0 ? 0 : static_cast<std::size_t>(rank) - 1;
    if (index >= sorted.size()) {
        index = sorted.size() - 1;
    }
    return sorted[index];
}

} // namespace

void accumulateSignalStats(const AudioFile& audio, RenderStats& stats) {
    double sumSquares = 0.0;
    double sum = 0.0;
    std::int64_t count = 0;
    for (const auto& channel : audio.channels) {
        for (const float v : channel) {
            if (!std::isfinite(v)) {
                ++stats.nonFiniteSamples;
                continue;
            }
            const float a = std::fabs(v);
            stats.peak = a > stats.peak ? a : stats.peak;
            sumSquares += static_cast<double>(v) * static_cast<double>(v);
            sum += static_cast<double>(v);
            ++count;
        }
    }
    if (count > 0) {
        stats.rms = std::sqrt(sumSquares / static_cast<double>(count));
        stats.dc = sum / static_cast<double>(count);
    }
}

bool render(processor::Instance& instance, const BlockPlan& plan, const Timeline& timeline,
            const RenderOptions& options, const AudioFile& input, std::int64_t frames, AudioFile& output,
            RenderStats& stats, std::string& error) {
    const AudioFile* one[1] = {&input};
    return render(instance, plan, timeline, options, std::span<const AudioFile* const>(one, 1), frames, output, stats,
                  error);
}

bool render(processor::Instance& instance, const BlockPlan& plan, const Timeline& timeline,
            const RenderOptions& options, std::span<const AudioFile* const> inputs, std::int64_t frames,
            AudioFile& output, RenderStats& stats, std::string& error) {
    static const AudioFile kNoFile;
    const AudioFile& input = !inputs.empty() && inputs[0] != nullptr ? *inputs[0] : kNoFile;
    stats = RenderStats{};
    if (!instance.isActive()) {
        error = "render: the instance is not active";
        return false;
    }
    const processor::Spec& spec = instance.spec();
    const processor::Configure& configure = instance.configuration();
    std::uint32_t mainInput = processor::BusSpec::kNoPair;
    std::uint32_t mainOutput = processor::BusSpec::kNoPair;
    std::uint32_t inputOrdinal = 0;
    std::uint32_t outputOrdinal = 0;
    std::vector<std::uint32_t> inputChannels;
    std::vector<std::uint32_t> outputChannels;
    for (std::size_t i = 0; i < spec.buses.size(); ++i) {
        const std::uint32_t channels = configure.buses[i].layout.channelCount();
        if (spec.buses[i].direction == processor::BusDirection::Input) {
            if (spec.buses[i].kind == processor::BusKind::Main && mainInput == processor::BusSpec::kNoPair) {
                mainInput = static_cast<std::uint32_t>(i);
                inputOrdinal = static_cast<std::uint32_t>(inputChannels.size());
            }
            inputChannels.push_back(channels);
        } else {
            if (spec.buses[i].kind == processor::BusKind::Main && mainOutput == processor::BusSpec::kNoPair) {
                mainOutput = static_cast<std::uint32_t>(i);
                outputOrdinal = static_cast<std::uint32_t>(outputChannels.size());
            }
            outputChannels.push_back(channels);
        }
    }
    if (mainOutput == processor::BusSpec::kNoPair) {
        error = "render: the instance has no main output bus";
        return false;
    }
    const std::uint32_t inChannels = mainInput == processor::BusSpec::kNoPair ? 0u : inputChannels[inputOrdinal];
    const std::uint32_t outChannels = outputChannels[outputOrdinal];
    if (input.numChannels() != 0 && input.numChannels() != inChannels) {
        error = "render: input has " + std::to_string(input.numChannels()) + " channels, the main input bus has " +
                std::to_string(inChannels);
        return false;
    }
    if (!input.isRectangular()) {
        error = "render: input channels have different lengths";
        return false;
    }
    // A file per input bus, in the Spec order of the input buses (ADR-0049 rule 5). Entry 0 is the
    // main path, checked above; the rest - a sidechain, an aux return - must match their bus's
    // channel count and the render's sample rate. Their length is the render's: short files are
    // padded with zeros and long ones trimmed, because the length of a render is the main path's.
    const bool mainIsOrdinalZero = inputOrdinal == 0 && inChannels > 0;
    for (std::size_t i = mainIsOrdinalZero ? 1u : 0u; i < inputChannels.size(); ++i) {
        const AudioFile* file = i < inputs.size() ? inputs[i] : nullptr;
        if (file == nullptr || file->numChannels() == 0) {
            continue;
        }
        const std::string bus = "render: the file for input bus " + std::to_string(i);
        if (file->numChannels() != inputChannels[i]) {
            error = bus + " has " + std::to_string(file->numChannels()) + " channels, the bus has " +
                    std::to_string(inputChannels[i]);
            return false;
        }
        if (!file->isRectangular()) {
            error = bus + " has channels of different lengths";
            return false;
        }
        if (file->sampleRate > 0.0 && file->sampleRate != configure.sampleRate) {
            error = bus + " is at " + std::to_string(static_cast<std::int64_t>(std::llround(file->sampleRate))) +
                    " Hz, the render is at " +
                    std::to_string(static_cast<std::int64_t>(std::llround(configure.sampleRate))) + " Hz";
            return false;
        }
    }
    const std::int64_t totalFrames = input.numChannels() != 0 ? input.numFrames() : frames;
    if (totalFrames < 0 || totalFrames > static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max())) {
        error = "render: length is out of range for a single in-memory pass";
        return false;
    }
    if (options.startPosition > std::numeric_limits<base::SamplePosition>::max() - totalFrames) {
        error = "render: startPosition + length overflows the sample position";
        return false;
    }
    if (!plan.validate(configure.maxFrames, error)) {
        return false;
    }
    if (!timeline.isSorted()) {
        error = "render: the timeline is not sorted by time (call Timeline::sort())";
        return false;
    }
    const bool alias = options.inPlace && spec.has(processor::CapabilityInPlace) && inChannels > 0;

    // ---- everything below allocates only here, before the first realtime scope ---------------
    const base::NonRealtime nrt;
    output.sampleRate = configure.sampleRate;
    output.resize(outChannels, totalFrames);
    for (auto& channel : output.channels) {
        std::fill(channel.begin(), channel.end(), options.outputSentinel);
    }
    AudioFile silence;
    if (input.numChannels() == 0 && inChannels > 0) {
        silence.resize(inChannels, totalFrames);
    }
    const AudioFile& source = input.numChannels() != 0 ? input : silence;
    const std::vector<const float*> inPointers = source.channelPointers();
    std::vector<float*> outPointers = output.channelPointers();
    std::vector<const float*> aliasPointers;
    if (alias) {
        const std::uint32_t shared = inChannels < outChannels ? inChannels : outChannels;
        aliasPointers.assign(inChannels, nullptr);
        for (std::uint32_t c = 0; c < inChannels; ++c) {
            aliasPointers[c] = c < shared ? outPointers[c] : inPointers[c];
        }
    }
    stats.aliased = alias;
    const float* const* inputTable = alias ? aliasPointers.data() : inPointers.data();

    // Scratch for the buses the files do not cover: silence in, discarded out.
    std::vector<audio::Buffer<float>> extraInputs;
    std::vector<audio::Buffer<float>> extraOutputs;
    for (std::size_t i = 0; i < inputChannels.size(); ++i) {
        extraInputs.emplace_back(nrt, i == inputOrdinal && inChannels > 0 ? 0u : inputChannels[i], configure.maxFrames);
    }
    for (std::size_t i = 0; i < outputChannels.size(); ++i) {
        extraOutputs.emplace_back(nrt, i == outputOrdinal ? 0u : outputChannels[i], configure.maxFrames);
    }
    // The other buses' files staged to the render's length (padded or trimmed), so that a block
    // never runs off the end of a file shorter than the main path.
    std::vector<AudioFile> stagedInputs(inputChannels.size());
    std::vector<std::vector<const float*>> stagedPointers(inputChannels.size());
    for (std::size_t i = mainIsOrdinalZero ? 1u : 0u; i < inputChannels.size(); ++i) {
        const AudioFile* file = i < inputs.size() ? inputs[i] : nullptr;
        if (file == nullptr || file->numChannels() == 0) {
            continue;
        }
        stagedInputs[i].sampleRate = configure.sampleRate;
        stagedInputs[i].resize(inputChannels[i], totalFrames);
        const std::int64_t copied = file->numFrames() < totalFrames ? file->numFrames() : totalFrames;
        for (std::uint32_t c = 0; c < inputChannels[i]; ++c) {
            std::memcpy(stagedInputs[i].channels[c].data(), file->channels[c].data(),
                        static_cast<std::size_t>(copied) * sizeof(float));
        }
        const AudioFile& staged = stagedInputs[i];
        stagedPointers[i] = staged.channelPointers();
    }

    std::vector<processor::InputBus> inputBuses(inputChannels.size());
    std::vector<processor::OutputBus> outputBuses(outputChannels.size());
    for (std::size_t i = 0; i < inputChannels.size(); ++i) {
        inputBuses[i].layout = configure.buses[spec.buses.size() > i ? i : 0].layout; // refined below
        inputBuses[i].active = true;
    }
    {
        std::size_t in = 0;
        std::size_t out = 0;
        for (std::size_t i = 0; i < spec.buses.size(); ++i) {
            if (spec.buses[i].direction == processor::BusDirection::Input) {
                inputBuses[in].layout = configure.buses[i].layout;
                inputBuses[in].active = configure.buses[i].active;
                ++in;
            } else {
                outputBuses[out].layout = configure.buses[i].layout;
                outputBuses[out].active = configure.buses[i].active;
                ++out;
            }
        }
    }

    events::Stream eventsIn(nrt, static_cast<std::uint32_t>(timeline.events.size() + 1));
    events::Stream eventsOut(nrt, 256);
    rt::RealtimeThreadContext context(nrt, rt::RealtimeThreadContext::Config{});
    events::Transport transport = timeline.transport.value_or(events::Transport{});
    const bool haveTransport = timeline.transport.has_value();
    const double ppqPerFrame = transport.ppqPerFrame(configure.sampleRate);

    std::vector<double> micros;
    if (options.measure) {
        micros.reserve(static_cast<std::size_t>(totalFrames / (plan.kind == BlockPlan::Kind::Fixed ? plan.size : 1) + 2));
    }
    std::size_t eventCursor = 0;
    std::size_t automationCursor = 0;
    BlockSequence sequence(plan);
    BlockStats& bs = stats.blocks;
    bs.smallest = std::numeric_limits<Frames>::max();
    stats.latency = instance.latency();
    stats.tail = instance.tail();
    // The counting handler is always installed: a render must report a violation, never abort on
    // one. With realtimeCheck off, allocations inside process() are allowed and go uncounted.
    const std::uint64_t violationsStart = gViolations.load(std::memory_order_relaxed);
    ViolationCounter counter(true);

    const auto runBlock = [&](std::int64_t offset, Frames n, bool withTraffic) {
        const auto first = static_cast<std::uint32_t>(offset);
        const base::SamplePosition position = options.startPosition + offset;
        const base::SamplePosition blockEnd = position + n;

        if (alias && n > 0) {
            const std::uint32_t shared = inChannels < outChannels ? inChannels : outChannels;
            for (std::uint32_t c = 0; c < shared; ++c) {
                std::memcpy(outPointers[c] + first, inPointers[c] + first, static_cast<std::size_t>(n) * sizeof(float));
            }
        }
        for (std::size_t i = 0; i < inputBuses.size(); ++i) {
            if (i == inputOrdinal && inChannels > 0) {
                inputBuses[i].audio = audio::View<const float>(inputTable, inChannels, n, first);
            } else if (!stagedPointers[i].empty()) {
                inputBuses[i].audio = audio::View<const float>(stagedPointers[i].data(), inputChannels[i], n, first);
            } else {
                inputBuses[i].audio = extraInputs[i].constView().slice(0, n);
            }
            inputBuses[i].constantMask = 0;
        }
        for (std::size_t i = 0; i < outputBuses.size(); ++i) {
            if (i == outputOrdinal) {
                outputBuses[i].audio = audio::View<float>(outPointers.data(), outChannels, n, first);
            } else {
                outputBuses[i].audio = extraOutputs[i].view().slice(0, n);
            }
            outputBuses[i].constantMask = 0;
        }

        eventsIn.clear();
        eventsOut.clear();
        if (withTraffic) {
            // Counted from the stream's own counter, not from push()'s answer: a release that
            // arrives at a full stream is admitted by dropping an earlier non-release (ADR-0006), so
            // push() says yes while an event was still lost.
            const std::uint64_t droppedBefore = eventsIn.dropped();
            while (eventCursor < timeline.events.size() && timeline.events[eventCursor].time < blockEnd) {
                events::Event event = timeline.events[eventCursor].event;
                const base::SamplePosition rel = timeline.events[eventCursor].time < position
                                                     ? 0
                                                     : timeline.events[eventCursor].time - position;
                event.frame = static_cast<Frames>(rel);
                static_cast<void>(eventsIn.push(event));
                ++eventCursor;
            }
            stats.droppedEvents += eventsIn.dropped() - droppedBefore;
            params::AutomationInbox& inbox = instance.automation();
            while (automationCursor < timeline.automation.size() && timeline.automation[automationCursor].time < blockEnd) {
                const TimedAutomation& src = timeline.automation[automationCursor];
                const base::SamplePosition rel = src.time < position ? 0 : src.time - position;
                if (!inbox.push(params::AutomationPoint{static_cast<Frames>(rel), src.param, src.value, src.kind, src.scope})) {
                    ++stats.droppedAutomation;
                }
                ++automationCursor;
            }
        }
        if (haveTransport && n > 0) {
            transport.samplePosition = timeline.transport->samplePosition + offset;
            transport.ppqPosition = timeline.transport->ppqPosition + ppqPerFrame * static_cast<double>(offset);
            transport.secondsPosition = timeline.transport->secondsPosition + static_cast<double>(offset) / configure.sampleRate;
        }

        // The allocations the thread calling process() makes inside it, counted on that thread's registration, so that
        // a model's worker thread allocating in the same interval does not count (UnReal Reverb, 2026-09-28: 450
        // "allocations in process()" with no violation, all its realtime mode's worker's). A thread the registry had no
        // room for falls back to the global count, which over-reports rather than hides.
        const std::uint64_t allocationsBefore = base::guard::allocationCount();
        std::uint64_t ownAllocations = 0;
        bool ownCounted = false;
        const std::uint64_t start = options.measure ? base::monotonicNanos() : 0;
        processor::ProcessStatus status = processor::ProcessStatus::Error;
        {
            rt::RealtimeScope scope(context);
            const std::uint64_t ownBefore = scope.registered() ? base::guard::threadAllocationCount() : 0;
            std::optional<base::guard::ScopedAllow> allow;
            if (!options.realtimeCheck) {
                allow.emplace();
            }
            processor::Block block;
            block.inputs = std::span<const processor::InputBus>(inputBuses.data(), inputBuses.size());
            block.outputs = std::span<processor::OutputBus>(outputBuses.data(), outputBuses.size());
            block.eventsIn = &eventsIn;
            block.eventsOut = &eventsOut;
            block.transport = haveTransport ? &transport : nullptr;
            block.frames = n;
            block.position = position;
            block.flags = processor::FlagSteadyTime | (configure.mode == processor::RenderMode::Offline ? processor::FlagOffline : 0u);
            block.rt = &scope.token();
            status = instance.process(block); // which publishes the parameter snapshot (ADR-0007)
            if (scope.registered()) {
                ownAllocations = base::guard::threadAllocationCount() - ownBefore;
                ownCounted = true;
            }
        }
        const std::uint64_t stop = options.measure ? base::monotonicNanos() : 0;
        stats.allocations += ownCounted ? ownAllocations : base::guard::allocationCount() - allocationsBefore;
        ++stats.statusCounts[static_cast<std::size_t>(status) < 4 ? static_cast<std::size_t>(status) : 3];

        if (n == 0) {
            ++stats.zeroLengthCalls;
            return;
        }
        if (options.measure) {
            const double us = static_cast<double>(stop - start) / 1000.0;
            micros.push_back(us);
            if (us > bs.worstMicros) {
                bs.worstMicros = us;
                bs.worstIndex = bs.count;
            }
        }
        ++bs.count;
        bs.smallest = n < bs.smallest ? n : bs.smallest;
        bs.largest = n > bs.largest ? n : bs.largest;
    };

    if (options.liveClock) {
        instance.fixLiveClock(*options.liveClock);
    }
    std::int64_t offset = 0;
    while (offset < totalFrames) {
        const Frames n = sequence.next(totalFrames - offset);
        if (n == 0) {
            runBlock(offset, 0, false);
            continue;
        }
        if (options.zeroLengthEvery > 0 && static_cast<std::uint64_t>(bs.count + 1) % options.zeroLengthEvery == 0) {
            runBlock(offset, 0, false);
        }
        runBlock(offset, n, true);
        offset += n;
    }
    if (options.liveClock) {
        instance.unfixLiveClock();
    }
    stats.rtViolations = gViolations.load(std::memory_order_relaxed) - violationsStart;

    if (bs.count == 0) {
        bs.smallest = 0;
    } else if (options.measure) {
        double total = 0.0;
        for (const double us : micros) {
            total += us;
        }
        bs.meanMicros = total / static_cast<double>(bs.count);
        std::sort(micros.begin(), micros.end());
        bs.p50Micros = percentile(micros, 0.50);
        bs.p90Micros = percentile(micros, 0.90);
        bs.p99Micros = percentile(micros, 0.99);
    }
    accumulateSignalStats(output, stats);
    return true;
}

std::string describe(const RenderStats& stats) {
    std::ostringstream s;
    s << "blocks: " << stats.blocks.count << " (smallest " << stats.blocks.smallest << ", largest " << stats.blocks.largest
      << ", zero-length calls " << stats.zeroLengthCalls << (stats.aliased ? ", in place" : "") << ")\n";
    if (stats.blocks.count > 0 && stats.blocks.worstIndex >= 0) {
        s << "time per block: mean " << stats.blocks.meanMicros << " us, p50 " << stats.blocks.p50Micros << " us, p90 "
          << stats.blocks.p90Micros << " us, p99 " << stats.blocks.p99Micros << " us"
          << (stats.blocks.p99Underpowered() ? "*" : "") << ", worst " << stats.blocks.worstMicros << " us (block "
          << stats.blocks.worstIndex << ")\n";
        if (stats.blocks.p99Underpowered()) {
            // Worded for the failing side, as keel bench's footnote is: enough blocks would not make
            // the value trustworthy, only 95 % likely to reach past the true 99th percentile.
            s << "  * p99 from " << stats.blocks.count << " blocks, fewer than " << kP99TailBlocks
              << ": too few to be 95 % likely to contain a block above the true 99th percentile"
              << (stats.blocks.count < 100 ? "; below 100 blocks it is the worst block" : "") << "\n";
        }
    }
    s << "status: continue " << stats.statusCounts[0] << ", tail " << stats.statusCounts[1] << ", sleep "
      << stats.statusCounts[2] << ", error " << stats.statusCounts[3] << "\n";
    s << "peak: " << stats.peak << "  rms: " << stats.rms << "  dc: " << stats.dc << "\n";
    s << "non-finite samples: " << stats.nonFiniteSamples << "\n";
    s << "realtime violations: " << stats.rtViolations << "  allocations in process(): " << stats.allocations << "\n";
    s << "dropped: " << stats.droppedEvents << " events, " << stats.droppedAutomation << " automation points\n";
    s << "latency: " << stats.latency << " frames  tail: " << stats.tail << " frames\n";
    return s.str();
}

} // namespace keel::render
