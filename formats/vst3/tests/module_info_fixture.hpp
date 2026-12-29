#pragma once

#include <keel/processor/testing/gain_model.hpp>

#include <cstdlib>

namespace keel::formats::vst3::testing {

// Discovery must never create a processor: doing so makes this fixture abort the metadata host.
class MetadataModel : public processor::testing::GainModel {
public:
    MetadataModel() { std::abort(); }

    static const processor::Spec& spec() {
        static const processor::Spec description = [] {
            processor::Spec value = processor::testing::GainModel::spec();
            value.id = "com.keel.metadata-fixture";
            value.name = "Keel \"雪\" \\\n🎛 012345678901234567890123456789012345678901234567890123456789";
            value.vendor = "Écho \"Lab\" \\ 🛰";
            value.url = "https://example.invalid/path?q=\"quoted\"&x=\\value";
            value.version = {3, 2, 17};
            value.categories = processor::CategoryInstrument | processor::CategorySynthesizer;
            return value;
        }();
        return description;
    }
};

} // namespace keel::formats::vst3::testing
