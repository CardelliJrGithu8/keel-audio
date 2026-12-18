// The application shell: command-line parsing, configuration files, device listing and a
// headless run on the null backend.

#include <keel/app/app.hpp>
#include <keel/base/file.hpp>
#include <keel/devices/null_backend.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/testing/test.hpp>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace keel;
using namespace keel::app;

namespace {

base::Result<Options> parse(const base::NonRealtime& nrt, std::vector<const char*> args) {
    args.insert(args.begin(), "app");
    return parseCommandLine(nrt, static_cast<int>(args.size()), args.data());
}

std::string readWhole(std::FILE* file) {
    std::rewind(file);
    std::string text;
    char buffer[512];
    std::size_t got = 0;
    while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        text.append(buffer, got);
    }
    return text;
}

} // namespace

KEEL_TEST(app_parses_the_command_line) {
    const base::NonRealtime nrt;
    auto options = parse(nrt, {"--output", "Speakers", "--input", "Mic", "--rate", "44100", "--buffer", "128", "--channels", "2",
                              "--input-channels", "1", "--exclusive", "--midi-in", "Keyboard", "--midi-out", "Synth", "--tempo", "90",
                              "--session", "s.json", "--param", "gain.gain=0.5", "--param", "gain.mute=1", "--headless", "--seconds", "0.5",
                              "--workers", "3"});
    KEEL_REQUIRE(options.ok());
    const Options& o = options.value();
    KEEL_CHECK_EQ(o.config.outputDevice, std::string("Speakers"));
    KEEL_CHECK_EQ(o.config.inputDevice, std::string("Mic"));
    KEEL_CHECK_NEAR(o.config.sampleRate, 44100.0, 1e-9);
    KEEL_CHECK_EQ(o.config.bufferFrames, 128u);
    KEEL_CHECK_EQ(o.config.outputChannels, 2u);
    KEEL_CHECK_EQ(o.config.inputChannels, 1u);
    KEEL_CHECK(o.config.exclusive);
    KEEL_CHECK_EQ(o.config.midiInput, std::string("Keyboard"));
    KEEL_CHECK_EQ(o.config.midiOutput, std::string("Synth"));
    KEEL_CHECK_NEAR(o.config.tempo, 90.0, 1e-9);
    KEEL_CHECK_EQ(o.config.workers, 3u);
    KEEL_CHECK_EQ(o.config.session, std::string("s.json"));
    KEEL_REQUIRE_EQ(o.parameters.size(), std::size_t{2});
    KEEL_CHECK_EQ(o.parameters[0].id, std::string("gain.gain"));
    KEEL_CHECK_EQ(o.parameters[0].value, std::string("0.5"));
    KEEL_CHECK_EQ(o.parameters[1].id, std::string("gain.mute"));
    KEEL_CHECK(o.headless);
    KEEL_CHECK_NEAR(o.seconds, 0.5, 1e-12);
    KEEL_CHECK_FALSE(o.listDevices);
    KEEL_CHECK_FALSE(o.help);

    auto defaults = parse(nrt, {});
    KEEL_REQUIRE(defaults.ok());
    KEEL_CHECK(defaults.value().config.outputDevice.empty());
    KEEL_CHECK_NEAR(defaults.value().config.tempo, 120.0, 1e-9);
    KEEL_CHECK_FALSE(defaults.value().config.exclusive);
    auto flags = parse(nrt, {"--list-devices", "--help"});
    KEEL_REQUIRE(flags.ok());
    KEEL_CHECK(flags.value().listDevices);
    KEEL_CHECK(flags.value().help);
    KEEL_CHECK(std::strstr(usage(), "--list-devices") != nullptr);
}

KEEL_TEST(app_rejects_bad_flags) {
    const base::NonRealtime nrt;
    KEEL_CHECK(!parse(nrt, {"--rate"}).ok());
    KEEL_CHECK(!parse(nrt, {"--rate", "fast"}).ok());
    KEEL_CHECK(!parse(nrt, {"--buffer", "-5"}).ok());
    KEEL_CHECK(!parse(nrt, {"--bogus"}).ok());
    KEEL_CHECK(!parse(nrt, {"--param", "novalue"}).ok());
    KEEL_CHECK(!parse(nrt, {"--param", "=1"}).ok());
    KEEL_CHECK(!parse(nrt, {"--tempo", "0"}).ok());
    KEEL_CHECK(!parse(nrt, {"--workers", "x"}).ok());
    KEEL_CHECK(!parse(nrt, {"--workers", "64"}).ok());
    KEEL_CHECK(!parse(nrt, {"--workers"}).ok());
    KEEL_CHECK(!parse(nrt, {"--seconds", "-1"}).ok());
    KEEL_CHECK(!parse(nrt, {"--output"}).ok());
    KEEL_CHECK(!parse(nrt, {"--config"}).ok());
}

KEEL_TEST(app_config_round_trips_through_json) {
    Config c;
    c.outputDevice = "wasapi:{abc}";
    c.inputDevice = "Mic";
    c.sampleRate = 96000.0;
    c.bufferFrames = 64;
    c.outputChannels = 2;
    c.inputChannels = 1;
    c.exclusive = true;
    c.midiInput = "Keys";
    c.midiOutput = "Out";
    c.tempo = 133.5;
    c.session = "song.json";
    const std::string json = c.toJson();
    KEEL_CHECK(json.find("\"output\"") != std::string::npos);
    Config d;
    KEEL_REQUIRE(d.applyJson(json).ok());
    KEEL_CHECK_EQ(d.outputDevice, c.outputDevice);
    KEEL_CHECK_EQ(d.inputDevice, c.inputDevice);
    KEEL_CHECK_NEAR(d.sampleRate, 96000.0, 1e-9);
    KEEL_CHECK_EQ(d.bufferFrames, 64u);
    KEEL_CHECK_EQ(d.outputChannels, 2u);
    KEEL_CHECK_EQ(d.inputChannels, 1u);
    KEEL_CHECK(d.exclusive);
    KEEL_CHECK_EQ(d.midiInput, std::string("Keys"));
    KEEL_CHECK_EQ(d.midiOutput, std::string("Out"));
    KEEL_CHECK_NEAR(d.tempo, 133.5, 1e-9);
    KEEL_CHECK_EQ(d.session, std::string("song.json"));

    // Partial documents keep the other fields; hand-written integers are accepted for rates.
    Config e;
    e.outputDevice = "keep";
    KEEL_REQUIRE(e.applyJson("{\"sampleRate\": 48000, \"tempo\": 100, \"bufferFrames\": 256}").ok());
    KEEL_CHECK_EQ(e.outputDevice, std::string("keep"));
    KEEL_CHECK_NEAR(e.sampleRate, 48000.0, 1e-9);
    KEEL_CHECK_NEAR(e.tempo, 100.0, 1e-9);
    KEEL_CHECK_EQ(e.bufferFrames, 256u);
    KEEL_CHECK(!e.applyJson("not json").ok());
    KEEL_CHECK(!e.applyJson("[1, 2]").ok());
}

KEEL_TEST(app_config_file_is_read_first_and_flags_override) {
    const base::NonRealtime nrt;
    const char* path = "keel_app_test_config.json";
    Config c;
    c.outputDevice = "FromFile";
    c.sampleRate = 44100.0;
    c.bufferFrames = 96;
    KEEL_REQUIRE(c.save(nrt, path).ok());
    auto options = parse(nrt, {"--rate", "48000", "--config", path});
    KEEL_REQUIRE(options.ok());
    KEEL_CHECK_EQ(options.value().configPath, std::string(path));
    KEEL_CHECK_EQ(options.value().config.outputDevice, std::string("FromFile"));
    KEEL_CHECK_NEAR(options.value().config.sampleRate, 48000.0, 1e-9); // the flag wins wherever it stands
    KEEL_CHECK_EQ(options.value().config.bufferFrames, 96u);
    static_cast<void>(base::removeFile(nrt, path));
    auto missing = parse(nrt, {"--config", "keel_app_no_such_config.json"});
    KEEL_REQUIRE(missing.ok()); // a new file: defaults now, written at exit
    KEEL_CHECK(missing.value().config.outputDevice.empty());
}

KEEL_TEST(app_lists_devices) {
    const base::NonRealtime nrt;
    devices::DeviceManager manager;
    manager.addAudioBackend(std::make_unique<devices::NullAudioBackend>());
    manager.addMidiBackend(std::make_unique<devices::NullMidiBackend>());
    std::FILE* file = std::tmpfile();
    KEEL_REQUIRE(file != nullptr);
    listDevices(nrt, manager, file);
    const std::string text = readWhole(file);
    std::fclose(file);
    KEEL_CHECK(text.find("Null output [default]") != std::string::npos);
    KEEL_CHECK(text.find("null:input") != std::string::npos);
    KEEL_CHECK(text.find("MIDI inputs:\n  (none)") != std::string::npos);
}

KEEL_TEST(app_runs_headless_on_the_null_backend) {
    const base::NonRealtime nrt;
    Options options;
    options.config.outputDevice = "null:output";
    options.config.inputDevice = "Null input"; // resolved by name
    options.config.bufferFrames = 240;
    options.config.session = "keel_app_test_session.json";
    options.parameters.push_back(ParameterSetting{"gain.gain", "0.5"});
    options.headless = true;
    options.seconds = 0.25;
    static_cast<void>(base::removeFile(nrt, options.config.session.c_str()));
    RunSummary summary;
    const int code = runWithOptions(nrt, productFor<processor::testing::GainModel>(), options, nullptr, &summary);
    KEEL_CHECK_EQ(code, 0);
    KEEL_CHECK(summary.streamOpened);
    KEEL_CHECK_FALSE(summary.windowShown);
    KEEL_CHECK_EQ(summary.stream.backend, std::string("null"));
    KEEL_CHECK_EQ(summary.stream.bufferFrames, 240u);
    KEEL_CHECK_EQ(summary.stream.inputChannels, 2u);
    // WHAT THIS RUN PROVES IS NOT HOW FAST THE MACHINE IS. This used to require 20 callbacks -
    // "250 ms of 5 ms periods, with slack" - which is a threshold on the scheduler rather than on
    // the code: the null backend is paced, so on a saturated machine the process is woken fewer
    // times inside the same 250 ms of wall clock and the test reports a starved run the way it would
    // report a broken stream. Bad Memory's first -Worktree gate went red on exactly that, with four
    // sessions' gates alive at once, and the same binary passed three times out of three when the
    // machine was quiet. It is the shape the suspend detection dealt with this morning: a check on
    // elapsed progress reports contention as failure, and at the ctest level the two are identical.
    //
    // THE NUMBER, from the same test on the same machine two hours apart: 2.26 s when it failed with
    // four gates in flight, 0.45 s and 0.48 s when it passed on an idle box. Five times slower.
    //
    // I could not reproduce that deliberately, and the reason is worth more than the fix. Thirty-two
    // spinning threads left the count untouched - 52 callbacks against 51 quiet - because spinning
    // threads do not take what four ctest suites take: a hundred tests each allocating, opening
    // files, linking and thrashing memory bandwidth. A paced backend misses callbacks competing with
    // THAT and not with arithmetic. A synthetic load has to match the KIND of contention, not only
    // the amount, and mine matched neither the kind nor the effect while looking like a fair test.
    //
    // So what is asserted is the stream's own arithmetic, which no amount of load can change: every
    // callback carried a full buffer, and the host turned every callback into exactly one block.
    // Printed rather than only asserted: the count IS the machine's state, and a reader meeting a
    // surprise here wants to know whether the run got 50 callbacks or 4 before anything else.
    std::printf("    headless run: %llu callbacks of %u frames in %.2f s of wall clock\n",
                static_cast<unsigned long long>(summary.streamStats.callbacks), summary.stream.bufferFrames,
                options.seconds);
    KEEL_CHECK(summary.streamStats.callbacks >= 1); // it ran at all
    KEEL_CHECK_EQ(summary.streamStats.framesProcessed,
                  summary.streamStats.callbacks * std::uint64_t{summary.stream.bufferFrames});
    KEEL_CHECK_EQ(summary.hostStats.blocks, summary.streamStats.callbacks);
    KEEL_CHECK_EQ(summary.hostStats.processErrors, std::uint64_t{0});
    KEEL_CHECK(base::fileExists(nrt, options.config.session.c_str()));
    // The saved session carries the parameter set on the command line.
    auto bytes = base::readFile(nrt, options.config.session.c_str());
    KEEL_REQUIRE(bytes.ok());
    const std::string text(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
    KEEL_CHECK(text.find("gain.gain") != std::string::npos);
    static_cast<void>(base::removeFile(nrt, options.config.session.c_str()));
}

// The review of 2026-11-12, host F2: a session the build refuses to load was overwritten at exit with the
// defaults it fell back to. It is left as it was, and the run's session goes beside it.
KEEL_TEST(app_a_session_it_could_not_load_is_not_written_over) {
    const base::NonRealtime nrt;
    Options options;
    options.config.outputDevice = "null:output";
    options.config.bufferFrames = 240;
    options.config.session = "keel_app_test_refused_session.json";
    options.headless = true;
    options.seconds = 0.05;
    const std::string refused = "not json, or a newer build's";
    const std::string beside = options.config.session + ".recovered.json";
    static_cast<void>(base::removeFile(nrt, beside.c_str()));
    KEEL_REQUIRE(base::writeFile(nrt, options.config.session.c_str(),
                                 std::span<const std::byte>(reinterpret_cast<const std::byte*>(refused.data()), refused.size())).ok());
    RunSummary summary;
    const int code = runWithOptions(nrt, productFor<processor::testing::GainModel>(), options, nullptr, &summary);
    KEEL_CHECK_EQ(code, 0);
    auto bytes = base::readFile(nrt, options.config.session.c_str());
    KEEL_REQUIRE(bytes.ok());
    KEEL_CHECK(std::string(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()) == refused);
    KEEL_CHECK(base::fileExists(nrt, beside.c_str()));
    static_cast<void>(base::removeFile(nrt, options.config.session.c_str()));
    static_cast<void>(base::removeFile(nrt, beside.c_str()));
}

KEEL_TEST(app_reports_errors_with_exit_codes) {
    const base::NonRealtime nrt;
    const Product product = productFor<processor::testing::GainModel>();
    Options options;
    options.headless = true;
    options.seconds = 0.05;
    options.config.outputDevice = "no such device anywhere";
    KEEL_CHECK_EQ(runWithOptions(nrt, product, options), 2);
    options.config.outputDevice = "null:output";
    options.parameters.push_back(ParameterSetting{"gain.nope", "1"});
    KEEL_CHECK_EQ(runWithOptions(nrt, product, options), 2);
    options.parameters.clear();
    options.config.exclusive = true; // the null backend has no exclusive mode
    KEEL_CHECK_EQ(runWithOptions(nrt, product, options), 3);
    options.config.exclusive = false;
    options.help = true;
    KEEL_CHECK_EQ(runWithOptions(nrt, product, options), 0);
    options.help = false;
    options.listDevices = true;
    KEEL_CHECK_EQ(runWithOptions(nrt, product, options), 0);
    Product empty;
    options.listDevices = false;
    KEEL_CHECK_EQ(runWithOptions(nrt, empty, options), 2);
    const char* argv[] = {"app", "--nonsense"};
    KEEL_CHECK_EQ(run(product, 2, argv), 1);
}
