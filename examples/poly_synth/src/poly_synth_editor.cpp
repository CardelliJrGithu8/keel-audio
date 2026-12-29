#include <keel/examples/poly_synth_editor.hpp>

#include <keel/examples/poly_synth.hpp>
#include <keel/params/spec.hpp>
#include <keel/params/table.hpp>
#include <keel/ui/widgets/visual_systems.hpp>

#include <string>
#include <utility>
#include <vector>

namespace keel::examples {

void PolySynthEditor::build() {
    using namespace ui;
    // The synth's editor reflows: given more room, the header spreads, the parameter groups widen and
    // the modulation matrix takes the full width. It never goes below the size its controls need.
    SizePolicy sizing;
    sizing.resizing = Resizing::Reflow;
    // THE FLOOR IS THE PROTECTION, NOT THE PREFERRED SIZE. An axis left at zero takes the preferred
    // size as its minimum, which leaves a host with a screen smaller than that no legal size at all -
    // it can only refuse the editor, clip it or scroll it. Lowering the preferred size (which is what
    // this editor needed when it asked for 803 points on an 800-point screen) moves the problem
    // rather than removing it, and it comes back the first time the layout grows. High Wired Nerves'
    // correction, 2026-09-21: they declare 1256x764 preferred against a 1256x648 floor and the gap is
    // what makes a small screen legal.
    //
    // 640x420 is where this layout stops being usable rather than a round number: below it the two
    // knob columns have no room for their labels and the matrix loses its last row.
    sizing.minimum = {640.0f, 420.0f};
    setSizePolicy(sizing);
    // The person's choice of appearance (docs/VISUAL_SYSTEM.md §11 and §16), offered before the tree
    // is built so that the tree is built in it: Keel's dark, which this editor has always worn,
    // Keel's light, every one of Keel's visual systems from Bright Studio to Surreal, and a
    // high-contrast dark for anyone who needs more than any of them gives, on by itself while
    // Windows' high contrast is (§15). The picker is in the header; the choice is the person's,
    // kept beside the presets and never in one.
    std::vector<Appearance::Choice> choices = visualSystemChoices({"dark", "Dark", Theme::defaultDark()});
    choices.insert(choices.begin() + 1, {"light", "Light", Theme::defaultLight()});
    appearance().offer(std::move(choices));
    Scene& s = scene();
    Panel& root = s.root().emplace<Panel>();
    root.setId("editor");
    root.setBorder(false);
    root.setRadius(0.0f);
    root.setBackground(theme::kColorBackground);
    // The window everything stands on: a visual system's scenery, under a veil words read on.
    root.setGround(true);
    LayoutStyle rs;
    rs.direction = FlexDirection::Column;
    rs.padding = Edges::uniform(14.0f);
    rs.gap = 12.0f;
    rs.grow = 1.0f;
    rs.alignSelf = Align::Stretch;
    rs.alignItems = Align::Stretch;
    root.setLayout(rs);

    // Header: title, the preset bar, bypass.
    Element& header = root.emplace<Element>();
    header.layoutStyle().alignItems = Align::Center;
    header.layoutStyle().gap = 14.0f;
    header.emplace<Label>("Keel Poly Synth", theme::kFontTitle);
    presets_ = &header.emplace<PresetBar>(instance(), presets::Library::Config{PolySynth::factoryPresets(), std::string(), true});
    historyBar_ = &header.emplace<HistoryBar>(history());
    presets_->setHistory(&history());
    Element& spacer = header.emplace<Element>();
    spacer.layoutStyle().grow = 1.0f;
    header.emplace<AppearancePicker>(appearance(), "");
    Toggle& bypass = header.emplace<Toggle>("Bypass");
    static_cast<void>(parameters().bind(bypass, params::kBypassId));

    // Body: one panel of knobs per parameter group, then the output meter.
    Element& body = root.emplace<Element>();
    body.layoutStyle().gap = 12.0f;
    body.layoutStyle().alignItems = Align::Stretch;
    body.layoutStyle().grow = 1.0f; // the height the window gains
    // The groups go in TWO columns, not one. In one they made the editor 803 logical pixels tall,
    // which is taller than the 800-pixel screen it is opened on here - a host can only refuse that,
    // clip it or scroll it, and Live was measured asking for 1592x1606 device pixels on
    // 2026-09-18. The width was never the problem: it asked for 796 of the 1280 available. So the
    // spare width pays for the height (poly_synth_editor_fits_a_screen_it_will_be_opened_on).
    Element& groups = body.emplace<Element>();
    groups.layoutStyle().gap = 10.0f;
    groups.layoutStyle().grow = 1.0f; // and the width
    groups.layoutStyle().alignItems = Align::Start;
    Element& columnA = groups.emplace<Element>();
    columnA.layoutStyle().direction = FlexDirection::Column;
    columnA.layoutStyle().gap = 10.0f;
    columnA.layoutStyle().grow = 1.0f;
    columnA.layoutStyle().alignItems = Align::Stretch;
    Element& columnB = groups.emplace<Element>();
    columnB.layoutStyle().direction = FlexDirection::Column;
    columnB.layoutStyle().gap = 10.0f;
    columnB.layoutStyle().grow = 1.0f;
    columnB.layoutStyle().alignItems = Align::Stretch;
    const params::Table& table = PolySynth::table();
    Panel* panel = nullptr;
    Element* row = nullptr;
    std::uint32_t groupIndex = 0;
    std::uint32_t currentGroup = 0xFFFFFFFFu;
    for (const params::Spec& spec : table.descriptors()) {
        if ((spec.flags & params::Hidden) != 0u) {
            continue;
        }
        if (panel == nullptr || spec.group != currentGroup) {
            currentGroup = spec.group;
            // Alternating rather than splitting the list in half: the groups are not the same
            // height, and alternating keeps the two columns within one group of each other whatever
            // the product's table holds.
            panel = &((groupIndex++ % 2 == 0 ? columnA : columnB).emplace<Panel>());
            // The heading names the group, so a screen reader says "Filter, Cutoff" rather than
            // reading the heading and the three knobs as four unrelated things in a row.
            panel->setAccessibleName(std::string(table.groupName(spec.group)));
            LayoutStyle ps;
            ps.direction = FlexDirection::Column;
            ps.padding = Edges::uniform(10.0f);
            ps.gap = 6.0f;
            panel->setLayout(ps);
            panel->emplace<Label>(table.groupName(spec.group), theme::kFontSmall, theme::kColorTextMuted);
            row = &panel->emplace<Element>();
            row->layoutStyle().gap = 14.0f;
        }
        if (spec.enumLabels != nullptr) {
            // A named choice is a dropdown (M35), a value a knob.
            Dropdown& dropdown = row->emplace<Dropdown>();
            dropdown.layoutStyle().alignSelf = Align::Center;
            static_cast<void>(parameters().bind(dropdown, spec.id));
            dropdowns_.push_back(&dropdown);
            continue;
        }
        Knob& knob = row->emplace<Knob>();
        knob.setDiameter(48.0f);
        static_cast<void>(parameters().bind(knob, spec.id));
        knobs_.push_back(&knob);
    }

    Panel& output = body.emplace<Panel>();
    output.setId("output");
    // Not "Output": the parameter group beside it is already called that, and two groups with one
    // name is how a screen reader loses a person.
    output.setAccessibleName("Metering");
    LayoutStyle os;
    os.direction = FlexDirection::Column;
    os.padding = Edges::uniform(12.0f);
    os.gap = 6.0f;
    os.alignItems = Align::Center;
    output.setLayout(os);
    output.emplace<Label>("Out", theme::kFontSmall, theme::kColorTextMuted);
    meter_ = &output.emplace<Meter>(2);
    meter_->setAccessibleName("Output level"); // a meter cannot know what it is metering
    meter_->layoutStyle().grow = 1.0f;
    meter_->layoutStyle().minHeight = 160.0f;
    meters().bind(*meter_);

    // The modulation matrix: its editing facet over the synth's matrix, committed through the
    // synth (compile and publish) with the state marked dirty for the host.
    if (PolySynth* synth = instance().modelAs<PolySynth>()) {
        surface_.emplace(synth->matrix(), PolySynth::table(), [this, synth]() -> base::Status {
            const base::Status committed = synth->commitMatrix();
            if (committed.ok()) {
                instance().bridge().markDirty();
            }
            return committed;
        });
        // MIDI learn: only the product owns the runtime, so it is the product that says what a
        // moved controller is. The sequence is remembered here, so one movement binds once however
        // often the editor polls.
        surface_->setControllerWatch([synth, seen = std::uint64_t{0}](std::uint32_t& number) mutable {
            const mod::Runtime* runtime = synth->runtime();
            if (runtime == nullptr) {
                return false;
            }
            std::uint32_t moved = 0;
            std::uint64_t sequence = 0;
            if (!runtime->movedController(moved, sequence) || sequence == seen) {
                return false;
            }
            seen = sequence;
            number = moved;
            return true;
        });
        matrix_ = &root.emplace<MatrixPanel>(*surface_);
        matrix_->setHistory(&history());
        // The panel's rows are the model's, and a step changes them under it; the bar keeps its
        // own token, so both listen without either taking the other's place.
        static_cast<void>(history().addObserver([this] {
            if (matrix_ != nullptr) {
                matrix_->refresh();
            }
        }));
        matrix_->setId("modulation");
    }
}

} // namespace keel::examples
