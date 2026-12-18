#include <keel/processor/testing/gain_model.hpp>
#include <keel/testing/test.hpp>

#include <array>
#include <string>

using namespace keel;
using namespace keel::processor;
using keel::processor::testing::GainModel;

KEEL_TEST(processor_controller_page_validation) {
    Spec spec = GainModel::spec();
    KEEL_CHECK(isValid(spec)); // Existing products need no declarations.
    std::array pages{
        ControllerPage{42, "Performance", "Main", {GainModel::kGainId, {}, params::kBypassId}},
        ControllerPage{7, "Mute", "", {GainModel::kMuteId, GainModel::kGainId}},
    };
    spec.controllerPages = pages;
    KEEL_REQUIRE(isValid(spec));
    const auto original = pages;
    std::swap(pages[0], pages[1]);
    KEEL_CHECK(isValid(spec));
    pages = original;
    pages[1].id = pages[0].id;
    KEEL_CHECK_FALSE(isValid(spec));
    pages = original;
    pages[0].id = ControllerPage::kInvalidId;
    KEEL_CHECK_FALSE(isValid(spec));
    pages = original;
    pages[0].parameters = {};
    KEEL_CHECK_FALSE(isValid(spec));
    pages = original;
    pages[0].parameters[0] = params::Id::of("missing.parameter");
    KEEL_CHECK_FALSE(isValid(spec));
    pages[0].parameters[0].hash = GainModel::kGainId.hash; // A hash hit alone cannot resolve an ID.
    KEEL_CHECK_FALSE(isValid(spec));
    pages = original;
    pages[0].name = nullptr;
    KEEL_CHECK_FALSE(isValid(spec));
    pages[0].name = "";
    KEEL_CHECK_FALSE(isValid(spec));
    std::string label(ControllerPage::kMaxLabelBytes, 'a');
    pages[0].name = label.c_str();
    KEEL_CHECK(isValid(spec));
    label += 'a';
    pages[0].name = label.c_str();
    KEEL_CHECK_FALSE(isValid(spec));
    pages = original;
    pages[0].section = label.c_str();
    KEEL_CHECK_FALSE(isValid(spec));
    pages[0].section = nullptr;
    KEEL_CHECK_FALSE(isValid(spec));
}

KEEL_TEST(processor_controller_page_resolves_custom_bypass) {
    params::Spec custom = params::frameworkBypassSpec();
    custom.id = params::Id::of("product.bypass");
    params::Table::Builder builder;
    builder.add(custom);
    const auto table = builder.build();
    Spec spec = GainModel::spec();
    spec.parameters = &table;
    ControllerPage page{0, "Main", "", {params::kBypassId}};
    spec.controllerPages = {&page, 1};
    KEEL_CHECK_FALSE(isValid(spec)); // No framework bypass is appended when a product supplies one.
    page.parameters[0] = custom.id;
    KEEL_CHECK(isValid(spec));
}
