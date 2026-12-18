// The host simulator against the reference models.

#include <keel/processor/testing/gain_model.hpp>
#include <keel/render/examples/echo_model.hpp>
#include <keel/render/host_simulator.hpp>
#include <keel/testing/test.hpp>

#include <memory>

using namespace keel;
using keel::base::NonRealtime;
using keel::processor::testing::GainModel;
using keel::processor::testing::Host;

KEEL_TEST(render_host_simulator_passes_for_the_gain_model_and_records_host_requests) {
    const NonRealtime nrt;
    render::RecordingHostLink link;
    Host host(nrt, processor::Instance::create<GainModel>(nrt, link, base::Frames{12}));
    KEEL_REQUIRE(host.configure(48000.0, 256).ok());
    render::SimulationReport report;
    render::simulateAll(host, 48000.0, 256, report);
    for (const std::string& failure : report.failures) {
        KEEL_FAIL(failure.c_str());
    }
    KEEL_CHECK(report.ok());
    KEEL_CHECK(report.checks > 20);
    KEEL_CHECK_EQ(link.rescans, 4); // one per state round trip context: preset, duplicate, project, undo
    KEEL_CHECK_EQ(link.lastRescanFlags, static_cast<std::uint32_t>(processor::RescanValues));
    KEEL_CHECK(host.instance().isActive());
}

KEEL_TEST(render_host_simulator_passes_for_the_echo_example) {
    const NonRealtime nrt;
    render::RecordingHostLink link;
    Host host(nrt, processor::Instance::create<render::examples::EchoModel>(nrt, link, render::ControlMap{{"delaySeconds", 0.02}}));
    KEEL_REQUIRE(host.configure(48000.0, 256).ok());
    render::SimulationReport report;
    render::simulateAll(host, 48000.0, 256, report);
    for (const std::string& failure : report.failures) {
        KEEL_FAIL(failure.c_str());
    }
    KEEL_CHECK(report.ok());
}
