// keel_render: render a registered model from a scenario file (the offline host).
//
//   keel_render --scenario s.json --out render.wav [--measure] [--no-rtcheck] [--start <frames>]
//               [--in-place] [--zero-length-every <n>] [--load-state <file>] [--save-state <file>]
//   keel_render --list
//
// Exit codes: 0 ok, 1 usage, 2 scenario/input error, 3 render error, 4 realtime violations,
// 5 non-finite output.

#include <keel/base/rt_guard.hpp>
#include <keel/dsp/noise.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/render/block_plan.hpp>
#include <keel/render/golden.hpp>
#include <keel/render/host_simulator.hpp>
#include <keel/render/registry.hpp>
#include <keel/render/run.hpp>
#include <keel/render/scenario.hpp>

#include "report.hpp"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

namespace {

void usage() {
    std::puts("keel_render");
    std::puts("usage:");
    std::puts("  keel_render --scenario <file.json> --out <file.wav> [options]");
    std::puts("  keel_render --list");
    std::puts("options:");
    std::puts("  --measure                 time every block (mean, p50/p90/p99, worst)");
    std::puts("  --no-rtcheck              do not count realtime guard reports around process()");
    std::puts("  --start <frames>          position of the first frame (default 0); scenario times are absolute");
    std::puts("  --in-place                alias the main output onto the main input when the model allows it");
    std::puts("  --strict-parameters       also refuse a scenario whose \"parameters\" list lacks one the hosted model has");
    std::puts("                            (a listed parameter the model lacks, or an unresolved automation lane, always refuses)");
    std::puts("  --zero-length-every <n>   insert a zero-length process() call before every nth block");
    std::puts("  --load-state <file>       read a preset or instance state before activation (binary or JSON, detected)");
    std::puts("  --save-state <file>       write instance state after the render (.bin/.chunk/.klst binary, else JSON)");
    std::puts("  --stats-json <file>       write the render statistics (blocks, timings, realtime counters) as JSON");
    std::puts("  --trace [<n>]             keep up to n (default 64) realtime guard reports with frames and print them symbolised");
    std::puts("keel-render --validate <model> [--cycles <1..10000>] [--no-notes]");
    std::puts("                                 host simulations, lifecycle cycles, render, partition check; a model with a note");
    std::puts("                                 input is played four notes unless --no-notes says otherwise");
    std::puts("keel-render --params <model> [--json | --md | --schema]   the parameter table (text, JSON, Markdown) or the");
    std::puts("                                 JSON Schema of the instance state a preset stores");
}

/// The Keel validator host: drives a registered model through the host simulations (layout
/// negotiation, state round trips in every context, flush while inactive, reset storms), then
/// renders one second of noise under a fixed and a random block plan inside the realtime guard
/// and compares the two renders bit for bit. A model with a note input is played four notes as well:
/// fed noise alone an instrument renders silence, and two silences are equal whatever the model does
/// with its blocks. When both renders are silent all the same, the comparison is reported as not
/// made instead of as passed. Exit 0 when every check passes, 4 otherwise.
int validateModel(const std::string& name, int cycles, bool playNotes) {
    keel::render::registerBuiltinModels();
    keel::base::NonRealtime nrt;
    keel::render::RecordingHostLink link;
    std::unique_ptr<keel::processor::Instance> instance = keel::render::createInstance(name, nrt, link, {});
    if (instance == nullptr) {
        std::fprintf(stderr, "error: unknown model '%s' (use --list)\n", name.c_str());
        return 2;
    }
    std::printf("validating %s (%s)\n", name.c_str(), instance->spec().name);
    bool takesNotes = false;
    for (const keel::processor::NotePortSpec& port : instance->spec().notePorts) {
        takesNotes = takesNotes || port.direction == keel::processor::BusDirection::Input;
    }
    takesNotes = takesNotes && playNotes;
    keel::render::SimulationReport report;
    {
        keel::processor::testing::Host host(nrt, std::move(instance));
        keel::render::simulateAll(host, 48000.0, 512, report, cycles);
    }
    std::printf("host simulations: %d checks, %zu failures\n", report.checks, report.failures.size());
    std::printf("lifecycle: %d reconfigure/reset/deactivate/reactivate cycles (simulated host, no editor)\n", cycles);
    for (const std::string& failure : report.failures) {
        std::printf("  FAIL %s\n", failure.c_str());
    }
    int failures = static_cast<int>(report.failures.size());

    // One second of deterministic noise on every input channel of a stereo configuration.
    keel::render::Scenario scenario;
    scenario.model = name;
    scenario.sampleRate = 48000.0;
    scenario.maxFrames = 512;
    scenario.durationSeconds = 1.0;
    keel::render::AudioFile input;
    input.sampleRate = 48000.0;
    input.resize(2, 48000);
    for (std::uint32_t c = 0; c < 2; ++c) {
        keel::dsp::WhiteNoise noise(11, c);
        noise.process(input.channels[c].data(), 48000);
        for (float& v : input.channels[c]) {
            v *= 0.25f;
        }
    }
    if (takesNotes) {
        // Four notes that overlap, none starting or ending on a 512-frame boundary. Until 2026-11-13
        // no note was played, so an instrument's partition check compared silence with silence and
        // passed without checking anything (found by the Chaos Engine session).
        struct Played {
            double on;
            double off;
            std::int16_t key;
            float velocity;
        };
        for (const Played& note : {Played{0.031, 0.402, 48, 0.9f}, Played{0.113, 0.655, 60, 0.6f},
                                   Played{0.297, 0.811, 67, 0.8f}, Played{0.520, 0.937, 72, 0.5f}}) {
            scenario.notes.push_back(keel::render::ScenarioNote{note.on, true, note.key, note.velocity, 0, -1});
            scenario.notes.push_back(keel::render::ScenarioNote{note.off, false, note.key, 0.0f, 0, -1});
        }
    }
    int notMade = 0;
    keel::render::RenderResult fixed;
    keel::render::RenderResult random;
    keel::render::RunOptions options;
    options.render.realtimeCheck = true;
    std::string error;
    scenario.blocks = keel::render::BlockPlan::fixed(512);
    const bool fixedOk = keel::render::runScenario(scenario, input, options, fixed, error);
    if (!fixedOk) {
        std::printf("  FAIL render under fixed(512): %s\n", error.c_str());
        ++failures;
    }
    scenario.blocks = keel::render::BlockPlan::random(1, 512, 7);
    const bool randomOk = keel::render::runScenario(scenario, input, options, random, error);
    if (!randomOk) {
        std::printf("  FAIL render under random(1..512): %s\n", error.c_str());
        ++failures;
    }
    if (fixedOk && randomOk) {
        std::printf("render: %lld blocks fixed, %lld blocks random; peak %.4f; latency %u; tail %u\n",
                    static_cast<long long>(fixed.stats.blocks.count), static_cast<long long>(random.stats.blocks.count),
                    static_cast<double>(fixed.stats.peak), fixed.stats.latency, fixed.stats.tail);
        if (takesNotes) {
            std::printf("notes: %zu played and released during the render (the model has a note input)\n",
                        scenario.notes.size() / 2);
        }
        const std::uint64_t violations = fixed.stats.rtViolations + random.stats.rtViolations;
        const std::uint64_t allocations = fixed.stats.allocations + random.stats.allocations;
        std::printf("realtime: %llu violations, %llu allocations in process()%s\n", static_cast<unsigned long long>(violations),
                    static_cast<unsigned long long>(allocations), keel::base::guard::isCompiledIn() ? "" : " (guard not compiled in)");
        if (violations != 0 || allocations != 0) {
            std::puts("  FAIL realtime safety");
            ++failures;
        }
        if (fixed.stats.nonFiniteSamples != 0 || random.stats.nonFiniteSamples != 0) {
            std::puts("  FAIL non-finite output samples");
            ++failures;
        }
        const keel::render::Comparison comparison =
            keel::render::compare(random.output, fixed.output, keel::render::Tolerance::exact());
        if (comparison.equal && fixed.stats.peak == 0.0f && random.stats.peak == 0.0f) {
            // Equal, and it says nothing: silence is the same under every plan.
            std::puts("block-partition independence: NOT CHECKED - both renders are silent, and silence is the same "
                      "under every plan");
            ++notMade;
        } else if (comparison.equal) {
            std::puts("block-partition independence: bit-identical under both plans");
        } else {
            std::printf("  FAIL block-partition independence: %s\n", comparison.describe().c_str());
            ++failures;
        }
    }
    std::printf("host link: %d restarts, %d latency changes, %d rescans, %d dirty marks\n", link.restarts, link.latencyChanges,
                link.rescans, link.dirtyMarks);
    if (notMade != 0) {
        std::printf("%s: %d failure(s), %d check(s) not made\n", failures == 0 ? "PASS" : "FAIL", failures, notMade);
    } else {
        std::printf("%s: %d failure(s)\n", failures == 0 ? "PASS" : "FAIL", failures);
    }
    return failures == 0 ? 0 : 4;
}

int listModels() {
    keel::render::registerBuiltinModels();
    for (const auto& info : keel::render::registeredModels()) {
        std::printf("%-24s %s\n", info.name.c_str(), info.description.c_str());
    }
    return 0;
}

bool parseInteger(const std::string& text, long long& value) {
    if (text.empty()) {
        return false;
    }
    char* end = nullptr;
    value = std::strtoll(text.c_str(), &end, 10);
    return end != nullptr && *end == '\0';
}

} // namespace

int main(int argc, char** argv) {
    keel::tools::registerProductModels(); // generated by keel_add_render_tool()
    std::string scenarioPath;
    std::string outPath;
    std::string paramsModel;
    std::string validationModel;
    int validationCycles = 3;
    bool cyclesSpecified = false;
    bool validationNotes = true;
    std::string statsJsonPath;
    keel::tools::ParamsFormat paramsFormat = keel::tools::ParamsFormat::Text;
    bool trace = false;
    std::uint32_t traceLimit = 64;
    keel::render::RunOptions options;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next = [&](std::string& value) {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value after %s\n", arg.c_str());
                return false;
            }
            value = argv[++i];
            return true;
        };
        auto nextInteger = [&](long long& value) {
            std::string text;
            if (!next(text)) {
                return false;
            }
            if (!parseInteger(text, value)) {
                std::fprintf(stderr, "%s expects an integer, got '%s'\n", arg.c_str(), text.c_str());
                return false;
            }
            return true;
        };
        if (arg == "--list") {
            return listModels();
        }
        if (arg == "--validate") {
            if (!next(validationModel)) {
                return 1;
            }
            continue;
        }
        if (arg == "--help" || arg == "-h") {
            usage();
            return 0;
        }
        if (arg == "--cycles") {
            long long value = 0;
            if (!nextInteger(value) || value < 1 || value > 10000) {
                std::fputs("--cycles expects an integer from 1 to 10000\n", stderr);
                return 1;
            }
            validationCycles = static_cast<int>(value);
            cyclesSpecified = true;
        } else if (arg == "--no-notes") {
            validationNotes = false;
        } else if (arg == "--scenario") {
            if (!next(scenarioPath)) {
                return 1;
            }
        } else if (arg == "--out") {
            if (!next(outPath)) {
                return 1;
            }
        } else if (arg == "--measure") {
            options.render.measure = true;
        } else if (arg == "--no-rtcheck") {
            options.render.realtimeCheck = false;
        } else if (arg == "--in-place") {
            options.render.inPlace = true;
        } else if (arg == "--strict-parameters") {
            options.strictParameters = true;
        } else if (arg == "--load-state") {
            if (!next(options.loadStatePath)) {
                return 1;
            }
        } else if (arg == "--save-state") {
            if (!next(options.saveStatePath)) {
                return 1;
            }
        } else if (arg == "--start") {
            long long value = 0;
            if (!nextInteger(value)) {
                return 1;
            }
            options.render.startPosition = static_cast<keel::base::SamplePosition>(value);
        } else if (arg == "--zero-length-every") {
            long long value = 0;
            if (!nextInteger(value) || value < 0 || value > 0x7FFFFFFFll) {
                std::fputs("--zero-length-every expects a non-negative block count\n", stderr);
                return 1;
            }
            options.render.zeroLengthEvery = static_cast<keel::base::Frames>(value);
        } else if (arg == "--params") {
            if (!next(paramsModel)) {
                return 1;
            }
        } else if (arg == "--json") {
            paramsFormat = keel::tools::ParamsFormat::Json;
        } else if (arg == "--md") {
            paramsFormat = keel::tools::ParamsFormat::Markdown;
        } else if (arg == "--schema") {
            paramsFormat = keel::tools::ParamsFormat::Schema;
        } else if (arg == "--stats-json") {
            if (!next(statsJsonPath)) {
                return 1;
            }
        } else if (arg == "--trace") {
            trace = true;
            long long value = 0;
            if (i + 1 < argc && parseInteger(argv[i + 1], value) && value > 0) {
                traceLimit = static_cast<std::uint32_t>(value);
                ++i;
            }
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", arg.c_str());
            usage();
            return 1;
        }
    }
    if (!validationModel.empty()) {
        if (!paramsModel.empty() || !scenarioPath.empty() || !outPath.empty()) {
            std::fputs("--validate cannot be combined with parameter export or scenario rendering\n", stderr);
            return 1;
        }
        return validateModel(validationModel, validationCycles, validationNotes);
    }
    if (cyclesSpecified || !validationNotes) {
        std::fputs("--cycles and --no-notes require --validate\n", stderr);
        return 1;
    }
    if (!paramsModel.empty()) {
        return keel::tools::printParams(paramsModel, paramsFormat);
    }
    if (scenarioPath.empty() || outPath.empty()) {
        usage();
        return 1;
    }
    if (options.render.realtimeCheck && !keel::base::guard::isCompiledIn()) {
        std::fputs("note: allocation guard not compiled in (Guarded configuration only); realtime checks are limited\n", stderr);
    }
    if (trace) {
        keel::tools::installTrace(traceLimit); // reports are kept with their frames instead of aborting
    }

    keel::render::Scenario scenario;
    std::string error;
    if (!keel::render::loadScenario(scenarioPath, scenario, error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 2;
    }
    keel::render::RenderResult result;
    if (!keel::render::runScenario(scenario, options, result, error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 3;
    }
    if (!keel::render::writeWav(outPath, result.output, keel::render::WavFormat::Float32, error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 3;
    }
    std::printf("model: %s\nblock plan: %s\nstart position: %lld\nevents: %zu notes, %zu automation lanes%s\n%s",
                scenario.model.c_str(), scenario.blocks.describe().c_str(),
                static_cast<long long>(options.render.startPosition), scenario.notes.size(), scenario.automation.size(),
                scenario.transport.has_value() ? ", transport" : "", keel::render::describe(result.stats).c_str());
    for (const std::string& note : result.notes) {
        std::printf("note: %s\n", note.c_str());
    }
    if (result.stateLoaded || result.stateSaved) {
        std::printf("state module: %s (loaded: %s, saved: %s)\n", result.stateModuleId.c_str(),
                    result.stateLoaded ? "yes" : "no", result.stateSaved ? "yes" : "no");
    }
    std::printf("wrote %s\n", outPath.c_str());
    if (!statsJsonPath.empty()) {
        if (keel::tools::writeStatsJson(statsJsonPath, scenario, result, error)) {
            std::printf("wrote %s\n", statsJsonPath.c_str());
        } else {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return 3;
        }
    }
    if (trace) {
        keel::tools::printTrace();
    }

    if (result.stats.rtViolations > 0) {
        std::fputs("FAILED: realtime violations detected\n", stderr);
        return 4;
    }
    if (result.stats.nonFiniteSamples > 0) {
        std::fputs("FAILED: non-finite samples in output\n", stderr);
        return 5;
    }
    return 0;
}
