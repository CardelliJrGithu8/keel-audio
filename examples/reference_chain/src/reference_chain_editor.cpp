#include <keel/examples/reference_chain_editor.hpp>

#include <keel/examples/reference_chain.hpp>
#include <keel/params/spec.hpp>

namespace keel::examples {

void ReferenceChainEditor::build() {
    using namespace ui;
    // The chain's editor zooms: resized, it grows or shrinks as a whole (docs/UI_DESIGN.md §12).
    SizePolicy sizing;
    sizing.resizing = Resizing::Zoom;
    sizing.minimumZoom = 0.75f;
    sizing.maximumZoom = 2.0f;
    setSizePolicy(sizing);
    Scene& s = scene();
    Panel& root = s.root().emplace<Panel>();
    root.setId("editor");
    root.setBorder(false);
    root.setRadius(0.0f);
    root.setBackground(theme::kColorBackground);
    LayoutStyle rs;
    rs.direction = FlexDirection::Column;
    rs.padding = Edges::uniform(14.0f);
    rs.gap = 12.0f;
    rs.grow = 1.0f;
    rs.alignSelf = Align::Stretch;
    root.setLayout(rs);

    // Header: title on the left, bypass on the right.
    Element& header = root.emplace<Element>();
    header.layoutStyle().alignItems = Align::Center;
    header.layoutStyle().gap = 12.0f;
    header.emplace<Label>("Keel Reference Chain", theme::kFontTitle);
    Element& spacer = header.emplace<Element>();
    spacer.layoutStyle().grow = 1.0f;
    Toggle& bypass = header.emplace<Toggle>("Bypass");
    static_cast<void>(parameters().bind(bypass, params::kBypassId));

    // Body: a panel of knobs and the output meter.
    Element& body = root.emplace<Element>();
    body.layoutStyle().gap = 12.0f;
    body.layoutStyle().alignItems = Align::Stretch;
    Panel& controls = body.emplace<Panel>();
    controls.setId("controls");
    LayoutStyle cs;
    cs.direction = FlexDirection::Column;
    cs.padding = Edges::uniform(12.0f);
    cs.gap = 10.0f;
    controls.setLayout(cs);
    Element& oscillatorRow = controls.emplace<Element>();
    oscillatorRow.layoutStyle().gap = 14.0f;
    Element& filterRow = controls.emplace<Element>();
    filterRow.layoutStyle().gap = 14.0f;
    const params::Id ids[6] = {ReferenceChain::kWaveformId, ReferenceChain::kFrequencyId, ReferenceChain::kGainId,
                               ReferenceChain::kModeId,     ReferenceChain::kCutoffId,    ReferenceChain::kResonanceId};
    for (std::size_t i = 0; i < 6; ++i) {
        Element& row = i < 3 ? oscillatorRow : filterRow;
        knobs_[i] = &row.emplace<Knob>();
        knobs_[i]->setDiameter(52.0f);
        static_cast<void>(parameters().bind(*knobs_[i], ids[i]));
    }

    Panel& output = body.emplace<Panel>();
    output.setId("output");
    LayoutStyle os;
    os.direction = FlexDirection::Column;
    os.padding = Edges::uniform(12.0f);
    os.gap = 6.0f;
    os.alignItems = Align::Center;
    output.setLayout(os);
    output.emplace<Label>("Out", theme::kFontSmall, theme::kColorTextMuted);
    meter_ = &output.emplace<Meter>(2);
    meter_->layoutStyle().grow = 1.0f;
    meter_->layoutStyle().minHeight = 120.0f;
    meters().bind(*meter_);
}

} // namespace keel::examples
