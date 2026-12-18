// The processor conformance suite (RS-9) instantiated for the reference gain model, with and
// without latency, so that the framework bypass and the latency-compensated dry path are covered.

#include <keel/dsp/adaa_clipper.hpp>
#include <keel/dsp/adaa_waveshaper.hpp>
#include <keel/dsp/rate_converter.hpp>
#include <keel/processor/testing/gain_model.hpp>

#include "../processor/processor_conformance.hpp"

#include <array>
#include <cstdio>
#include <limits>
#include <span>
#include <string>
#include <vector>

using namespace keel;
using keel::processor::testing::GainModel;

namespace {

// Integration fixture: one independent nonlinear history per audio channel. It exercises the
// unit through Instance/automation/state/bypass; it is not a shipping fractional-latency product.
class ClippedGain : public GainModel {
public:
    explicit ClippedGain(dsp::ClipCurve curve)
        : clippers_{dsp::AdaaClipper<float>{curve}, dsp::AdaaClipper<float>{curve}} {}

    base::Status configure(const processor::Configure& configure) {
        const auto result = GainModel::configure(configure);
        reset();
        return result;
    }

    void reset() noexcept {
        GainModel::reset();
        for (auto& clip : clippers_) {
            clip.reset();
        }
    }

    processor::ProcessStatus process(processor::Block& block) noexcept {
        const auto result = GainModel::process(block);
        if (!block.outputs.empty()) {
            auto audio = block.outputs[0].audio;
            for (std::uint32_t channel = 0; channel < audio.numChannels(); ++channel) {
                for (std::uint32_t frame = 0; frame < block.frames; ++frame) {
                    audio.at(channel, frame) = clippers_[channel].tick(audio.at(channel, frame) * 4.0f);
                }
            }
        }
        return result;
    }

private:
    std::array<dsp::AdaaClipper<float>, 2> clippers_;
};

// A custom asymmetric curve shared by independent channel histories, with the same ADAA
// filtering/bypass limitations as ClippedGain. It is not a shipping latency-compensated product.
template <class Curve = dsp::PiecewiseCurve>
class CurvedGain : public GainModel {
public:
    base::Status configure(const processor::Configure& configuration) {
        KEEL_TRY(GainModel::configure(configuration));
        const dsp::CurvePoint points[] = {{-2, -.7}, {-.4, -.3}, {0, 0}, {.2, .6}, {1, .9}};
        KEEL_TRY(curve_.prepare(*configuration.nrt, points));
        for (auto& unit : units_) {
            KEEL_TRY(unit.prepare(*configuration.nrt, curve_));
        }
        reset();
        return {};
    }
    void reset() noexcept {
        GainModel::reset();
        for (auto& unit : units_) {
            unit.reset();
        }
    }
    processor::ProcessStatus process(processor::Block& block) noexcept {
        const auto status = GainModel::process(block);
        if (!block.outputs.empty()) {
            auto audio = block.outputs[0].audio;
            for (uint32_t c = 0; c < audio.numChannels(); ++c) {
                for (uint32_t f = 0; f < block.frames; ++f) {
                    audio.at(c, f) = units_[c].tick(4 * audio.at(c, f));
                }
            }
        }
        return status;
    }

private:
    Curve curve_;
    std::array<dsp::AdaaWaveshaper<float, Curve>, 2> units_;
};

// Test-only two-rate signal path: 2x up then down, sharing each immutable plan across channels.
// One source sample at a time makes delivery explicit: the first result arrives after 192 frames.
class ConvertedGain : public GainModel {
public:
    base::Status configure(const processor::Configure& configuration) {
        KEEL_TRY(GainModel::configure(configuration));
        KEEL_TRY(upPlan_.prepare(*configuration.nrt, 1, 2));
        KEEL_TRY(downPlan_.prepare(*configuration.nrt, 2, 1));
        for (uint32_t c = 0; c < 2; ++c) {
            KEEL_TRY(up_[c].prepare(*configuration.nrt, upPlan_));
            KEEL_TRY(down_[c].prepare(*configuration.nrt, downPlan_));
        }
        return {};
    }
    void reset() noexcept {
        GainModel::reset();
        for (uint32_t c = 0; c < 2; ++c) {
            up_[c].reset();
            down_[c].reset();
        }
    }
    [[nodiscard]] processor::Frames latency() const noexcept { return 192; }
    processor::ProcessStatus process(processor::Block& block) noexcept {
        const auto result = GainModel::process(block);
        if (!block.outputs.empty()) {
            auto audio = block.outputs[0].audio;
            for (uint32_t c = 0; c < audio.numChannels(); ++c) {
                for (uint32_t f = 0; f < block.frames; ++f) {
                    const float input = audio.at(c, f);
                    std::array<float, 2> high{};
                    std::array<float, 2> low{};
                    const auto a = up_[c].process({&input, 1}, high);
                    const auto b = down_[c].process({high.data(), a.produced}, low);
                    KEEL_ASSERT(!a.error.isSet() && !b.error.isSet() && a.consumed == 1 &&
                                b.consumed == a.produced && b.produced <= 1);
                    audio.at(c, f) = b.produced == 0 ? 0.0f : low[0];
                }
            }
        }
        return result;
    }

private:
    dsp::RateConversionPlan upPlan_, downPlan_;
    std::array<dsp::RateConverter<float>, 2> up_, down_;
};

// The gain model counts note ons and answers note offs with NoteEnd events, so the notes travel
// through every block plan without changing the audio.
conformance::Script gainScript(const char* name) {
    conformance::Script script;
    script.name = name;
    const uint32_t gain = GainModel::table().indexOf(GainModel::kGainId).value();
    script.automation = {{3, gain, 1.5f}, {200, gain, 0.25f}, {777, gain, 1.0f}, {1500, gain, 0.6f}};
    script.bypassToggles = {400, 1300};
    script.noteOn(90, 60, 0.8f);
    script.noteOff(1111, 60);
    script.total = 2048;
    script.start = 37;
    // Liveness (check 7): more gain may not mean less signal, and the gain at its top may not be
    // quieter than bypass. Both are true of this model by construction, which is why it is the one
    // to declare first: it is the reference the check itself is read against.
    script.liveness.control = gain;
    script.liveness.sweepPlain = {0.25f, 0.5f, 1.0f, 1.5f, 2.0f};
    script.liveness.belowBypassDb = 0.5; // at 2.0 it is 6 dB above the dry path, so this is strict
    // Moving controls (check 9): the framework's own models gate it.
    script.movingControls.gate = true;
    return script;
}

/// Kept wrong on purpose: reads its gain once per block, as a model does that evaluates a control at its
/// block's start. Every check that holds the gain still passes it; check 9 must catch it, by name.
class BlockGain : public GainModel {
public:
    processor::ProcessStatus process(processor::Block& block) noexcept {
        if (block.inputs.empty() || block.outputs.empty()) {
            return processor::ProcessStatus::Error;
        }
        const float gain = block.lane(GainModel::table().indexOf(kGainId).value_or(0)).last();
        const audio::View<const float> in = block.inputs[0].audio;
        const audio::View<float> out = block.outputs[0].audio;
        const std::uint32_t channels = in.numChannels() < out.numChannels() ? in.numChannels() : out.numChannels();
        for (std::uint32_t c = 0; c < channels; ++c) {
            for (processor::Frames f = 0; f < block.frames; ++f) {
                out.at(c, f) = in.at(c, f) * gain;
            }
        }
        return processor::ProcessStatus::Continue;
    }
};

/// Kept wrong on purpose: right at 48 kHz, and reading its gain once per block above 60 kHz, as a model whose
/// oversampling or decimation path differs by rate can. Only check 9's second rate sees it.
class HighRateBlockGain : public GainModel {
public:
    base::Status configure(const processor::Configure& configure) {
        highRate_ = configure.sampleRate > 60000.0;
        return GainModel::configure(configure);
    }

    processor::ProcessStatus process(processor::Block& block) noexcept {
        if (!highRate_ || block.inputs.empty() || block.outputs.empty()) {
            return GainModel::process(block);
        }
        const float gain = block.lane(GainModel::table().indexOf(kGainId).value_or(0)).last();
        const audio::View<const float> in = block.inputs[0].audio;
        const audio::View<float> out = block.outputs[0].audio;
        const std::uint32_t channels = in.numChannels() < out.numChannels() ? in.numChannels() : out.numChannels();
        for (std::uint32_t c = 0; c < channels; ++c) {
            for (processor::Frames f = 0; f < block.frames; ++f) {
                out.at(c, f) = in.at(c, f) * gain;
            }
        }
        return processor::ProcessStatus::Continue;
    }

private:
    bool highRate_ = false;
};

/// Check 9's click part on a model made for it: a level smoothed over 20 ms and read per frame, and a polarity switch
/// crossfaded per frame over 10 ms - both what the click part must pass - or, one at a time, each defect it exists
/// for: the level read once per control tick (a staircase where the lane ramps), the polarity flipped at once, and the
/// crossfade moved once per tick (a train of small steps).
enum class ClickFault { None, LevelOncePerTick, PolarityAtOnce, PolarityStepped };

constexpr params::Id kClickLevelId = params::Id::of("click.level");
constexpr params::Id kClickPolarityId = params::Id::of("click.polarity");

template <ClickFault Fault>
class ClickModel : public processor::ModelBase {
public:
    [[nodiscard]] static const params::Table& table() {
        static const params::Table kTable = [] {
            params::Table::Builder builder;
            builder.group("Click");
            builder.add(params::Spec{.id = kClickLevelId,
                                     .name = "Level",
                                     .shortName = "Lvl",
                                     .unit = "",
                                     .mapping = params::Mapping::linear(0.0f, 1.0f),
                                     .defaultPlain = 0.5f,
                                     .smoothing = {params::Smoothing::Exponential, 0.02f},
                                     .flags = params::Automatable});
            builder.add(params::Spec{.id = kClickPolarityId,
                                     .name = "Polarity",
                                     .shortName = "Pol",
                                     .unit = "",
                                     .mapping = params::Mapping::boolean(),
                                     .defaultPlain = 0.0f,
                                     .smoothing = {params::Smoothing::None, 0.0f},
                                     .flags = params::Automatable});
            return builder.build();
        }();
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
            spec.id = "org.keel.testing.click";
            spec.name = "Keel Click Fixture";
            spec.vendor = "Keel";
            spec.version = processor::Version{1, 0, 0};
            spec.categories = processor::CategoryAudioEffect;
            spec.buses = std::span<const processor::BusSpec>(kBuses);
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"click", 1};
            spec.controlInterval = 32;
            return spec;
        }();
        return kSpec;
    }

    [[nodiscard]] base::Status configure(const processor::Configure& configure) {
        rate_ = configure.sampleRate;
        level_ = table().indexOf(kClickLevelId).value_or(0);
        polarity_ = table().indexOf(kClickPolarityId).value_or(1);
        reset();
        return base::Status::success();
    }

    void reset() noexcept {
        fade_ = -1.0; // the first frame starts where the switch is
        held_ = -1.0f;
    }

    [[nodiscard]] processor::ProcessStatus process(processor::Block& block) noexcept {
        if (block.inputs.empty() || block.outputs.empty()) {
            return processor::ProcessStatus::Error;
        }
        const params::Lane level = block.lane(level_);
        const params::Lane polarity = block.lane(polarity_);
        const audio::View<const float> in = block.inputs[0].audio;
        const audio::View<float> out = block.outputs[0].audio;
        const std::uint32_t channels = in.numChannels() < out.numChannels() ? in.numChannels() : out.numChannels();
        const double step = 1.0 / (0.010 * rate_); // a 10 ms crossfade
        for (processor::Frames f = 0; f < block.frames; ++f) {
            const bool onTick = (block.position + static_cast<base::SamplePosition>(f)) % 32 == 0;
            const double target = polarity.at(f) >= 0.5f ? 1.0 : 0.0;
            fade_ = fade_ < 0.0 ? target : fade_;
            const auto toward = [&](double by) {
                return target > fade_ ? std::fmin(target, fade_ + by) : std::fmax(target, fade_ - by);
            };
            if constexpr (Fault == ClickFault::PolarityAtOnce) {
                fade_ = target;
            } else if constexpr (Fault == ClickFault::PolarityStepped) {
                fade_ = onTick ? toward(32.0 * step) : fade_;
            } else {
                fade_ = toward(step);
            }
            float gain = level.at(f);
            if constexpr (Fault == ClickFault::LevelOncePerTick) {
                held_ = (onTick || held_ < 0.0f) ? gain : held_;
                gain = held_;
            }
            const float signed_ = gain * static_cast<float>(1.0 - 2.0 * fade_);
            for (std::uint32_t c = 0; c < channels; ++c) {
                out.at(c, f) = in.at(c, f) * signed_;
            }
        }
        for (std::uint32_t c = channels; c < out.numChannels(); ++c) {
            for (processor::Frames f = 0; f < block.frames; ++f) {
                out.at(c, f) = 0.0f;
            }
        }
        return processor::ProcessStatus::Continue;
    }

private:
    double rate_ = 48000.0;
    std::uint32_t level_ = 0;
    std::uint32_t polarity_ = 1;
    double fade_ = -1.0;
    float held_ = -1.0f;
};

static_assert(processor::Model<ClickModel<ClickFault::None>>);

conformance::Script clickScript(const char* name) {
    conformance::Script script;
    script.name = name;
    const params::Table& table = ClickModel<ClickFault::None>::table();
    const uint32_t level = table.indexOf(kClickLevelId).value();
    const uint32_t polarity = table.indexOf(kClickPolarityId).value();
    script.automation = {{3, level, 0.8f}, {700, polarity, 1.0f}, {1500, level, 0.2f}};
    script.total = 2048;
    script.liveness.reasonOff = "a fixture for check 9's click part; its level is the reference gain model's, swept there";
    script.movingControls.gate = true;
    script.movingControls.clicks.run = true;
    script.movingControls.clicks.gate = true;
    script.movingControls.clicks.clickFree = {kClickPolarityId};
    return script;
}

/// Kept wrong on purpose: at the very top of its gain's range it plays NaN. Every block plan plays the same
/// NaN at the same frames, so check 9 must catch it by its finite test, not by comparing plans.
class NanAtTheTop : public GainModel {
public:
    processor::ProcessStatus process(processor::Block& block) noexcept {
        const processor::ProcessStatus status = GainModel::process(block);
        if (block.outputs.empty()) {
            return status;
        }
        const params::Lane gain = block.lane(GainModel::table().indexOf(kGainId).value_or(0));
        const audio::View<float> out = block.outputs[0].audio;
        for (std::uint32_t c = 0; c < out.numChannels(); ++c) {
            for (processor::Frames f = 0; f < block.frames; ++f) {
                if (gain.at(f) >= 2.0f) {
                    out.at(c, f) = std::numeric_limits<float>::quiet_NaN();
                }
            }
        }
        return status;
    }
};

} // namespace

KEEL_TEST(conformance_processor_gain_model) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<GainModel>(nrt, link); }, gainScript("GainModel"));
}

KEEL_TEST(conformance_processor_gain_model_with_latency) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<GainModel>(nrt, link, processor::Frames{24}); },
        gainScript("GainModel with 24 frames of latency"));
}

KEEL_TEST(conformance_processor_adaa_clipper) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    for (const auto curve : {dsp::ClipCurve::Hard, dsp::ClipCurve::SoftCubic}) {
        conformance::runProcessorConformance(
            ctx, nrt, [&]() { return processor::Instance::create<ClippedGain>(nrt, link, curve); },
            gainScript(curve == dsp::ClipCurve::Hard ? "ClippedGain hard" : "ClippedGain soft cubic"));
    }
}

KEEL_TEST(conformance_processor_rate_converter) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<ConvertedGain>(nrt, link); }, gainScript("ConvertedGain"));
}

KEEL_TEST(conformance_processor_piecewise_waveshaper) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<CurvedGain<>>(nrt, link); }, gainScript("CurvedGain piecewise"));
}

KEEL_TEST(conformance_processor_cubic_waveshaper) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<CurvedGain<dsp::CubicCurve>>(nrt, link); },
        gainScript("CurvedGain cubic"));
}

namespace {

/// How a model gets session state wrong, the two ways Bad Memory's did at once (their D-032).
enum class Leak {
    None,  ///< right: the session value is kept out of presets and ignored when one loads
    Write, ///< writes the session value into every context, presets included
    Read,  ///< keeps it out of presets but reads it back in every context, where an absent key reads 0
};

/// The gain model with a session clock: state that belongs to the running session - saved with a
/// project, never with a preset - as a memory's age or a player's preference does.
template <Leak kLeak>
class SessionGain : public GainModel {
public:
    void save(state::Tree& tree, processor::StateContext context) const {
        GainModel::save(tree, context);
        if (writes(context)) {
            tree.set("sessionClock", clock_);
        }
    }
    [[nodiscard]] base::Status load(const state::Tree& tree, processor::StateContext context) {
        KEEL_TRY(GainModel::load(tree, context));
        if (reads(context)) {
            clock_ = tree.get<std::int64_t>("sessionClock", 0);
        }
        return {};
    }
    void setClock(std::int64_t clock) noexcept { clock_ = clock; }

private:
    [[nodiscard]] static bool writes([[maybe_unused]] processor::StateContext context) noexcept {
        if constexpr (kLeak == Leak::Write) {
            return true;
        } else {
            return context != processor::StateContext::Preset;
        }
    }
    [[nodiscard]] static bool reads([[maybe_unused]] processor::StateContext context) noexcept {
        if constexpr (kLeak == Leak::Read) {
            return true;
        } else {
            return context != processor::StateContext::Preset;
        }
    }

    std::int64_t clock_ = 0;
};

template <Leak kLeak>
conformance::Script sessionScript(const char* name) {
    conformance::Script script = gainScript(name);
    script.editSessionState = [](processor::Instance& instance) {
        if (SessionGain<kLeak>* model = instance.modelAs<SessionGain<kLeak>>(); model != nullptr) {
            model->setClock(86400); // a session a day old
        }
    };
    return script;
}

} // namespace

namespace {

/// The gain model with a session PARAMETER that shapes the sound: a hand, as Virtual Theremin's hands
/// are - the player holds it, a project keeps it, a preset neither carries it nor changes it
/// (params::NotInPresets). Its script moves the hand, which the state round trip used to demand back
/// from a preset (their KEEL_AUDIT.md §5.1).
class HandGain : public GainModel {
public:
    static constexpr params::Id kHandId = params::Id::of("gain.hand");

    [[nodiscard]] static const params::Table& table() {
        static const params::Table kTable = [] {
            params::Table::Builder builder;
            builder.group("Gain");
            for (std::uint32_t i = 0; i < GainModel::table().size(); ++i) {
                builder.add(GainModel::table().at(i)); // the same gain and mute, at the same indices
            }
            builder.add(params::Spec{.id = kHandId,
                                     .name = "Hand",
                                     .shortName = "Hand",
                                     .unit = "",
                                     .mapping = params::Mapping::linear(0.0f, 1.0f),
                                     .defaultPlain = 0.0f,
                                     .smoothing = {params::Smoothing::None, 0.0f},
                                     .flags = params::Automatable | params::NotInPresets});
            return builder.build();
        }();
        return kTable;
    }

    [[nodiscard]] static const processor::Spec& spec() {
        static const processor::Spec kSpec = [] {
            processor::Spec spec = GainModel::spec();
            spec.id = "org.keel.testing.hand-gain";
            spec.name = "Keel Hand Gain";
            spec.parameters = &table();
            return spec;
        }();
        return kSpec;
    }

    [[nodiscard]] base::Status configure(const processor::Configure& configure) {
        KEEL_TRY(GainModel::configure(configure));
        handIndex_ = table().indexOf(kHandId).value();
        hand_.assign(configure.maxFrames, 0.0f);
        return base::Status::success();
    }

    [[nodiscard]] processor::ProcessStatus process(processor::Block& block) noexcept {
        const processor::ProcessStatus status = GainModel::process(block);
        if (status == processor::ProcessStatus::Error) {
            return status;
        }
        block.lane(handIndex_).render(std::span<float>(hand_.data(), block.frames));
        audio::View<float> out = block.outputs[0].audio;
        for (std::uint32_t c = 0; c < out.numChannels(); ++c) {
            float* dst = out.data(c);
            for (processor::Frames f = 0; f < block.frames; ++f) {
                dst[f] *= 0.5f + hand_[f];
            }
        }
        return status;
    }

private:
    std::uint32_t handIndex_ = 2;
    std::vector<float> hand_;
};

/// A model that saves part of its sound only in presets - a trim the product's editor sets - so a
/// project a host saves and reloads comes back with the trim at its default. Nothing checked a project
/// before 2026-09-28.
class PresetOnlyTrim : public GainModel {
public:
    void setTrim(float trim) noexcept { trim_ = trim; }
    void save(state::Tree& tree, processor::StateContext context) const {
        GainModel::save(tree, context);
        if (context == processor::StateContext::Preset) { // the defect: should be every context
            tree.set("trim", static_cast<double>(trim_));
        }
    }
    [[nodiscard]] base::Status load(const state::Tree& tree, processor::StateContext context) {
        KEEL_TRY(GainModel::load(tree, context));
        if (context == processor::StateContext::Preset) {
            trim_ = static_cast<float>(tree.get<double>("trim", 1.0));
        }
        return base::Status::success();
    }
    [[nodiscard]] processor::ProcessStatus process(processor::Block& block) noexcept {
        const processor::ProcessStatus status = GainModel::process(block);
        audio::View<float> out = block.outputs[0].audio;
        for (std::uint32_t c = 0; c < out.numChannels(); ++c) {
            float* dst = out.data(c);
            for (processor::Frames f = 0; f < block.frames; ++f) {
                dst[f] *= trim_;
            }
        }
        return status;
    }

private:
    float trim_ = 1.0f;
};

} // namespace

KEEL_TEST(conformance_processor_a_session_parameter_the_script_moves) {
    // Virtual Theremin's case: the script moves a parameter a preset does not carry. The project round
    // trip must bring it back, and the preset round trip must leave it where the fresh instance had it.
    const base::NonRealtime nrt;
    processor::HostLink link;
    conformance::Script script = gainScript("HandGain");
    const uint32_t hand = HandGain::table().indexOf(HandGain::kHandId).value();
    script.automation.push_back({150, hand, 0.8f});
    script.automation.push_back({900, hand, 0.3f});
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<HandGain>(nrt, link); }, script);
}

KEEL_TEST(conformance_processor_the_project_round_trip_catches_state_a_project_loses) {
    // Kept in the suite, silent: a model that saves its trim only in presets passes the preset round
    // trip and must fail the project one, by name.
    const base::NonRealtime nrt;
    processor::HostLink link;
    conformance::Script script = gainScript("PresetOnlyTrim");
    script.editState = [](processor::Instance& instance) {
        if (PresetOnlyTrim* model = instance.modelAs<PresetOnlyTrim>(); model != nullptr) {
            model->setTrim(0.5f);
        }
    };
    keel::testing::Context probe{keel::testing::Context::kSilent};
    conformance::ProcessorEvidence evidence;
    conformance::checkStateRoundTrip(
        probe, nrt, [&]() { return processor::Instance::create<PresetOnlyTrim>(nrt, link); }, script, "PresetOnlyTrim",
        evidence);
    std::printf("    a model that saves its trim only in presets: %u failures; %s", probe.failures(), probe.caught().c_str());
    KEEL_CHECK(probe.failures() > 0u);
    KEEL_CHECK(probe.caught().find("state round trip (project)") != std::string::npos);
    KEEL_CHECK(probe.caught().find("state round trip (preset)") == std::string::npos);
}

KEEL_TEST(conformance_processor_moving_controls_catches_a_control_read_once_per_block) {
    // Check 9's paths, kept in the suite (Context::kSilent), each matched against the text it must give.
    const base::NonRealtime nrt;
    processor::HostLink link;
    const auto blockGain = [&]() { return processor::Instance::create<BlockGain>(nrt, link); };
    conformance::Script script = gainScript("BlockGain");
    {
        keel::testing::Context probe{keel::testing::Context::kSilent};
        conformance::ProcessorEvidence evidence;
        conformance::checkMovingControls(probe, nrt, blockGain, script, "BlockGain", evidence);
        std::printf("    a gain read once per block, gated: %u failure(s); %s\n", probe.failures(), evidence.moving.c_str());
        KEEL_CHECK(probe.failures() > 0u);
        KEEL_CHECK(probe.caught().find("moving controls") != std::string::npos);
        KEEL_CHECK(probe.caught().find("'Gain' moving alone shows it") != std::string::npos);
    }
    {
        // Report-only: nothing reddens, nothing is recorded as passing, and the line says what failed.
        script.movingControls.gate = false;
        keel::testing::Context probe{keel::testing::Context::kSilent};
        conformance::ProcessorEvidence evidence;
        conformance::checkMovingControls(probe, nrt, blockGain, script, "BlockGain", evidence);
        std::printf("    the same, report-only: %s\n", evidence.moving.c_str());
        KEEL_CHECK_EQ(probe.failures(), 0u);
        KEEL_CHECK_EQ(probe.passes(), 0u);
        KEEL_CHECK(evidence.moving.find("FAILS") != std::string::npos);
        KEEL_CHECK(evidence.moving.find("REPORT-ONLY") != std::string::npos);
    }
    {
        // A declared finding on a model that no longer has it fails, so a set-aside cannot outlive its fix.
        conformance::Script fixed = gainScript("GainModel with a stale finding");
        fixed.movingControls.finding = "a stale finding, for this test";
        keel::testing::Context probe{keel::testing::Context::kSilent};
        conformance::ProcessorEvidence evidence;
        conformance::checkMovingControls(
            probe, nrt, [&]() { return processor::Instance::create<GainModel>(nrt, link); }, fixed, "stale", evidence);
        KEEL_CHECK(probe.failures() > 0u);
        KEEL_CHECK(probe.caught().find("NO LONGER REPRODUCES") != std::string::npos);
    }
    {
        // The ramp plays each control's whole range: a model wrong only at the top of one plays NaN there in
        // every plan alike, and the check says so although the plans agree.
        conformance::Script nan = gainScript("NanAtTheTop");
        keel::testing::Context probe{keel::testing::Context::kSilent};
        conformance::ProcessorEvidence evidence;
        conformance::checkMovingControls(
            probe, nrt, [&]() { return processor::Instance::create<NanAtTheTop>(nrt, link); }, nan, "NanAtTheTop",
            evidence);
        std::printf("    NaN at the top of the gain's range: %u failure(s); %s\n", probe.failures(), evidence.moving.c_str());
        KEEL_CHECK(probe.failures() > 0u);
        KEEL_CHECK(probe.caught().find("not finite in the single-frame render") != std::string::npos);
        KEEL_CHECK(evidence.moving.find("NOT FINITE") != std::string::npos);
    }
    {
        // A model wrong only above 60 kHz passes at the script's 48 kHz: the second rate must catch it, say where, and
        // name the control at that rate.
        conformance::Script high = gainScript("HighRateBlockGain");
        keel::testing::Context probe{keel::testing::Context::kSilent};
        conformance::ProcessorEvidence evidence;
        conformance::checkMovingControls(
            probe, nrt, [&]() { return processor::Instance::create<HighRateBlockGain>(nrt, link); }, high,
            "HighRateBlockGain", evidence);
        std::printf("    a gain read once per block above 60 kHz: %u failure(s); %s\n", probe.failures(),
                    evidence.moving.c_str());
        KEEL_CHECK(probe.failures() > 0u);
        KEEL_CHECK(probe.caught().find("at 96000 Hz, block plan") != std::string::npos);
        KEEL_CHECK(probe.caught().find("'Gain' moving alone shows it") != std::string::npos);
        KEEL_CHECK(evidence.moving.find("9 of 9 plans identical at 48000 Hz") != std::string::npos);
    }
}

// Check 9's click part on its fixture, every check with it, the click part gated: it passes.
KEEL_TEST(conformance_processor_click_fixture) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<ClickModel<ClickFault::None>>(nrt, link); },
        clickScript("ClickModel"));
}

// The reference gain model with the click part on: its gain is unsmoothed and steps at every host point by design,
// and its mute is not declared click-free, so both are measured and reported, and neither fails.
KEEL_TEST(conformance_processor_gain_model_clicks_are_reported) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    conformance::Script script = gainScript("GainModel, click part on");
    script.movingControls.clicks.run = true;
    script.movingControls.clicks.gate = true;
    keel::testing::Context probe{keel::testing::Context::kSilent};
    conformance::ProcessorEvidence evidence;
    conformance::checkMovingControls(
        probe, nrt, [&]() { return processor::Instance::create<GainModel>(nrt, link); }, script, "GainModel", evidence);
    std::printf("    %s\n", evidence.moving.c_str());
    for (const std::string& line : evidence.clickLines) {
        std::printf("%s\n", line.c_str());
    }
    KEEL_CHECK_EQ(probe.failures(), 0u);
    KEEL_CHECK(evidence.moving.find("2 failing") == std::string::npos);
    KEEL_CHECK(evidence.moving.find("0 failing and 2 over the gate but reported only") != std::string::npos);
    // The mute, a Bool, switches six times at scattered phases, on and off three times.
    bool sixSwitches = false;
    for (const std::string& line : evidence.clickLines) {
        sixSwitches = sixSwitches || (line.find("'Mute'") != std::string::npos && line.find("of 6 switches") != std::string::npos);
    }
    KEEL_CHECK(sixSwitches);
}

// Each defect the click part exists for, on the fixture, gated: each fails, naming its control - and the stepped
// crossfade says it is stepped.
KEEL_TEST(conformance_processor_click_part_catches_each_defect) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    const auto check = [&](auto factory, const char* label, const char* control, const char* text) {
        keel::testing::Context probe{keel::testing::Context::kSilent};
        conformance::ProcessorEvidence evidence;
        conformance::checkMovingControls(probe, nrt, factory, clickScript(label), label, evidence);
        std::printf("    %s: %u failure(s)%s\n", label, probe.failures(), evidence.moving.c_str());
        for (const std::string& line : evidence.clickLines) {
            std::printf("%s\n", line.c_str());
        }
        KEEL_CHECK(probe.failures() > 0u);
        KEEL_CHECK(probe.caught().find(std::string("'") + control + "'") != std::string::npos);
        KEEL_CHECK(probe.caught().find(text) != std::string::npos);
    };
    // Both periods fail at 10 ms; the second pass names the one the staircase is on.
    check([&]() { return processor::Instance::create<ClickModel<ClickFault::LevelOncePerTick>>(nrt, link); },
          "level read once per tick", "Level", "ON P = 32");
    check([&]() { return processor::Instance::create<ClickModel<ClickFault::PolarityAtOnce>>(nrt, link); },
          "polarity flipped at once", "Polarity", "FAILS (declared click-free)");
    check([&]() { return processor::Instance::create<ClickModel<ClickFault::PolarityStepped>>(nrt, link); },
          "crossfade moved once per tick", "Polarity", "STEPPED at P = 32");
    {
        // Report-only, the same defect reddens nothing and is recorded as nothing passing.
        conformance::Script script = clickScript("level read once per tick, report-only");
        script.movingControls.clicks.gate = false;
        keel::testing::Context probe{keel::testing::Context::kSilent};
        conformance::ProcessorEvidence evidence;
        conformance::checkMovingControls(
            probe, nrt, [&]() { return processor::Instance::create<ClickModel<ClickFault::LevelOncePerTick>>(nrt, link); },
            script, "report-only", evidence);
        std::printf("    the same, report-only:%s\n", evidence.moving.c_str());
        KEEL_CHECK_EQ(probe.failures(), 0u);
        KEEL_CHECK(evidence.moving.find("1 failing") != std::string::npos);
        KEEL_CHECK(evidence.moving.find("report-only") != std::string::npos);
    }
}

KEEL_TEST(conformance_processor_session_state_survives_a_preset_load) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<SessionGain<Leak::None>>(nrt, link); },
        sessionScript<Leak::None>("SessionGain"));
}

KEEL_TEST(conformance_processor_session_state_check_catches_each_way_of_losing_it) {
    // The check's failing paths, kept in the suite (Context::kSilent): Bad Memory's model got both of
    // these wrong at once, so each is broken here on its own and matched against the text of the check
    // that must catch it - a check that fired for another reason would not count.
    const base::NonRealtime nrt;
    processor::HostLink link;
    {
        keel::testing::Context probe{keel::testing::Context::kSilent};
        conformance::checkPresetKeepsSessionState(
            probe, nrt, [&]() { return processor::Instance::create<SessionGain<Leak::Write>>(nrt, link); },
            sessionScript<Leak::Write>("writes"), "writes");
        std::printf("    writes its session into every preset: %u failures; %s", probe.failures(), probe.caught().c_str());
        KEEL_CHECK(probe.caught().find("a preset carries session state") != std::string::npos);
        KEEL_CHECK(probe.caught().find("sessionClock") != std::string::npos); // the key is named
    }
    {
        keel::testing::Context probe{keel::testing::Context::kSilent};
        conformance::checkPresetKeepsSessionState(
            probe, nrt, [&]() { return processor::Instance::create<SessionGain<Leak::Read>>(nrt, link); },
            sessionScript<Leak::Read>("reads"), "reads");
        std::printf("    reads its session back from every preset: %u failures; %s", probe.failures(),
                    probe.caught().c_str());
        KEEL_CHECK(probe.caught().find("a preset load changed session state") != std::string::npos);
        KEEL_CHECK(probe.caught().find("a preset carries session state") == std::string::npos);
        KEEL_CHECK(probe.caught().find("sessionClock") != std::string::npos);
    }
    {
        keel::testing::Context probe{keel::testing::Context::kSilent};
        conformance::checkPresetKeepsSessionState(
            probe, nrt, [&]() { return processor::Instance::create<SessionGain<Leak::None>>(nrt, link); },
            sessionScript<Leak::None>("keeps"), "keeps");
        KEEL_CHECK_EQ(probe.failures(), 0u);
        KEEL_CHECK(probe.passes() >= 3u);
    }
}
