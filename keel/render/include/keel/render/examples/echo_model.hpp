#pragma once

#include <keel/audio/ops.hpp>
#include <keel/dsp/delay_line.hpp>
#include <keel/dsp/interpolation.hpp>
#include <keel/dsp/math.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/model.hpp>
#include <keel/render/registry.hpp>

#include <cmath>
#include <cstddef>
#include <vector>

// Feedback echo: one Hermite-interpolated delay line per channel, allocated in configure()
// (ported from Substrate's echo example). The model that exercises "everything the audio thread
// touches is allocated in configure() from explicit capacities" (RS-3).
//
// Controls: `delaySeconds` (default 0.25, clamped to [0, 10] and to at least kMinSpacingFrames),
// `feedback` (default 0.4, clamped to [0, 0.95]), `mix` (default 0.5, clamped to [0, 1]).
//
// Per sample and channel: d = line.read(readDelay); line.write(flush(x + feedback * d));
// y = x + mix * d. read() runs before write(), so the tap is the sample written readDelay + 1
// frames earlier: the first echo of an impulse lands exactly `spacing` frames later with
// amplitude mix * feedback^(k-1) for the k-th echo. Nothing depends on the block size or the
// absolute position, so every block plan gives bit-identical output.

namespace keel::render::examples {

using Frames = base::Frames;

class EchoModel : public processor::ModelBase {
public:
    using Line = dsp::DelayLine<dsp::interp::Hermite4>;

    static constexpr double kDefaultDelaySeconds = 0.25;
    static constexpr double kDefaultFeedback = 0.4;
    static constexpr double kDefaultMix = 0.5;
    static constexpr double kMaxDelaySeconds = 10.0;
    static constexpr double kMaxFeedback = 0.95;
    static constexpr double kMinSpacingFrames = 4.0;
    static constexpr double kMaxSpacingFrames = 4194304.0;
    static constexpr double kTailFloor = 0.001;

    [[nodiscard]] static const params::Table& table() {
        static const params::Table kTable = params::Table::Builder().build();
        return kTable;
    }

    [[nodiscard]] static const processor::Spec& spec() {
        static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo(), audio::ChannelLayout::mono()};
        static constexpr processor::BusSpec kBuses[] = {
            processor::BusSpec{"in", processor::BusDirection::Input, processor::BusKind::Main,
                               std::span<const audio::ChannelLayout>(kLayouts), false, processor::BusSpec::kNoPair},
            processor::BusSpec{"out", processor::BusDirection::Output, processor::BusKind::Main,
                               std::span<const audio::ChannelLayout>(kLayouts), false, 0},
        };
        static const processor::Spec kSpec = [] {
            processor::Spec spec;
            spec.id = "org.keel.examples.echo";
            spec.name = "Keel Echo";
            spec.vendor = "Keel";
            spec.version = processor::Version{1, 0, 0};
            spec.categories = processor::CategoryAudioEffect | processor::CategoryDelay;
            spec.capabilities = processor::CapabilityTail | processor::CapabilityInPlace;
            spec.buses = std::span<const processor::BusSpec>(kBuses);
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"echo", 1};
            return spec;
        }();
        return kSpec;
    }

    explicit EchoModel(const ControlMap& controls = {}) noexcept
        : delaySeconds_(controlValue(controls, "delaySeconds", kDefaultDelaySeconds, 0.0, kMaxDelaySeconds)),
          feedback_(static_cast<float>(controlValue(controls, "feedback", kDefaultFeedback, 0.0, kMaxFeedback))),
          mix_(static_cast<float>(controlValue(controls, "mix", kDefaultMix, 0.0, 1.0))) {}

    [[nodiscard]] base::Status configure(const processor::Configure& configure) {
        if (configure.nrt == nullptr) {
            return base::baseError(base::BaseError::InvalidArgument, "EchoModel: configure needs the NonRealtime token");
        }
        const std::uint32_t channels = configure.buses.empty() ? 2u : configure.buses[0].layout.channelCount();
        const double spacing = dsp::clamp(delaySeconds_ * configure.sampleRate, kMinSpacingFrames, kMaxSpacingFrames);
        const double readDelay = spacing - 1.0; // read() runs one frame ahead of write()
        const auto maxDelayFrames = static_cast<dsp::Frames>(std::ceil(readDelay));

        std::vector<Line> lines(channels);
        for (Line& line : lines) {
            KEEL_TRY(line.allocate(*configure.nrt, maxDelayFrames));
        }
        lines_ = std::move(lines);
        spacingFrames_ = spacing;
        readDelayFrames_ = readDelay;
        double repeats = 1.0;
        if (feedback_ > 0.0f) {
            repeats = std::ceil(std::log(kTailFloor) / std::log(static_cast<double>(feedback_)));
        }
        tailFrames_ = static_cast<Frames>(dsp::clamp(repeats * spacing, 0.0, 2147483647.0));
        reset();
        return base::Status::success();
    }

    void reset() noexcept {
        for (Line& line : lines_) {
            line.clear();
        }
    }

    [[nodiscard]] processor::ProcessStatus process(processor::Block& block) noexcept {
        if (block.inputs.empty() || block.outputs.empty()) {
            return processor::ProcessStatus::Error;
        }
        const audio::View<const float> in = block.inputs[0].audio;
        audio::View<float> out = block.outputs[0].audio;
        const std::uint32_t available = in.numChannels() < out.numChannels() ? in.numChannels() : out.numChannels();
        const std::uint32_t channels = static_cast<std::uint32_t>(lines_.size()) < available
                                           ? static_cast<std::uint32_t>(lines_.size())
                                           : available;
        for (std::uint32_t c = 0; c < channels; ++c) {
            Line& line = lines_[c];
            const float* src = in.data(c);
            float* dst = out.data(c);
            for (Frames f = 0; f < block.frames; ++f) {
                const float x = src[f]; // read before writing: the views may alias
                const float d = line.read(readDelayFrames_);
                line.write(dsp::flushDenormal(x + feedback_ * d));
                dst[f] = x + mix_ * d;
            }
        }
        for (std::uint32_t c = channels; c < out.numChannels(); ++c) {
            float* dst = out.data(c);
            for (Frames f = 0; f < block.frames; ++f) {
                dst[f] = 0.0f;
            }
            block.outputs[0].constantMask = processor::markConstant(block.outputs[0].constantMask, c);
        }
        return processor::ProcessStatus::Continue;
    }

    [[nodiscard]] Frames tail() const noexcept { return tailFrames_; }
    [[nodiscard]] double spacingFrames() const noexcept { return spacingFrames_; }
    [[nodiscard]] float feedback() const noexcept { return feedback_; }
    [[nodiscard]] float mix() const noexcept { return mix_; }

private:
    std::vector<Line> lines_;
    double delaySeconds_;
    double spacingFrames_ = 0.0;
    double readDelayFrames_ = 0.0;
    float feedback_;
    float mix_;
    Frames tailFrames_ = 0;
};

static_assert(processor::Model<EchoModel>);

} // namespace keel::render::examples
