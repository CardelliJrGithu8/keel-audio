#include <keel/ui/widgets/visual_systems.hpp>

#include <keel/ui/core/visual_design.hpp>
#include <keel/ui/widgets/looks.hpp>

#include "parametric_look.hpp"
#include "visual_builder.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

// Eighteen visual systems as data (docs/VISUAL_SYSTEM.md §7). Each is written the way a product
// would write its own: nine palette anchors for Codex's visual::compose, then the look's parts,
// light, proportions and inks, then the typography's treatment. Nothing here paints: the widgets'
// looks do, from these tokens.

namespace keel::ui::visual {

namespace {

using namespace build;

constexpr float kPi = std::numbers::pi_v<float>;

// ---- the systems -----------------------------------------------------------------------------------

Theme studio() {
    Builder b({hex(0xeef1f6), hex(0xffffff), hex(0xffffff), hex(0x111827), hex(0x5b6475), hex(0x1f5eff), hex(0xff4d5a),
               hex(0x00b37e), hex(0xd5dbe6)},
              10.0f, 1.0f, font(17.0f, 700.0f, -0.01f), font(11.5f, 650.0f, 0.06f, true), font(12.0f, 600.0f));
    b.part(look::part::kKnobCap, "dome").part(look::part::kKnobIndicator, "line").part(look::part::kKnobScale, "arc");
    b.part(look::part::kSliderTrack, "line").part(look::part::kSliderThumb, "disc").part(look::part::kToggleShape, "pill");
    b.part(look::part::kButtonShape, "raised").part(look::part::kPanelSurface, "flat").part(look::part::kPanelEdge, "line");
    b.part(look::part::kMeterStyle, "bar");
    b.part(look::part::kFieldShape, "box").part(look::part::kDropdownMark, "chevron").part(look::part::kTabStyle, "underline");
    b.part(look::part::kMenuHighlight, "fill").part(look::part::kMenuCheck, "tick").part(look::part::kTooltipShape, "card");
    b.part(look::part::kPopupFrame, "card").part(look::part::kListRows, "plain").part(look::part::kListHeader, "rule");
    b.part(look::part::kScrollbarStyle, "overlay");
    b.ink(look::ink::kWell, hex(0xf3f5f9)); // a pale well, so a placeholder's grey still reads in it
    b.metric(look::metric::kShadow, 0.35f).metric(look::metric::kShadowRadius, 8.0f).metric(look::metric::kShadowOffset, 3.0f);
    b.metric(look::metric::kSheen, 0.35f).metric(look::metric::kCapSize, 0.64f).metric(look::metric::kScaleWidth, 4.0f);
    b.ink(look::ink::kCap, hex(0xffffff)).ink(look::ink::kEdge, hex(0xd3dae6)).ink(look::ink::kUnlit, hex(0xe3e8f0));
    b.ink(look::ink::kMark, hex(0x111827)).ink(look::ink::kKey, hex(0xffffff));
    b.theme.setColor(theme::kColorMeterLow, hex(0x1f5eff));
    b.theme.setColor(theme::kColorMeterHigh, hex(0x7a5cff));
    b.theme.setColor(theme::kColorMeterPeak, hex(0xd93a47)); // deeper than the accent's red, to stand on the pale track
    return b.theme;
}

Theme neon() {
    Builder b({hex(0x07050f), hex(0x0e0a1c), hex(0x151028), hex(0xf6eaff), hex(0xa291c2), hex(0xff2fd5), hex(0x2ff3ff),
               hex(0xc6ff2f), hex(0x3a2a5e)},
              8.0f, 1.0f, font(17.0f, 600.0f, 0.12f, true, 3.0f), font(10.5f, 600.0f, 0.14f, true), font(12.0f, 600.0f, 0.02f, false, 2.0f));
    b.part(look::part::kKnobCap, "none").part(look::part::kKnobIndicator, "glow").part(look::part::kKnobScale, "arc");
    b.part(look::part::kSliderTrack, "line").part(look::part::kSliderThumb, "glow").part(look::part::kToggleShape, "pill");
    b.part(look::part::kButtonShape, "outline").part(look::part::kPanelSurface, "flat").part(look::part::kPanelEdge, "glow");
    b.part(look::part::kMeterStyle, "segments");
    b.part(look::part::kFieldShape, "underline").part(look::part::kDropdownMark, "triangle").part(look::part::kTabStyle, "underline");
    b.part(look::part::kMenuHighlight, "bar").part(look::part::kMenuCheck, "dot").part(look::part::kTooltipShape, "box");
    b.part(look::part::kPopupFrame, "outline").part(look::part::kListRows, "rules").part(look::part::kListHeader, "rule");
    b.part(look::part::kScrollbarStyle, "glow");
    b.metric(look::metric::kLight, 0.9f).metric(look::metric::kGlowRadius, 5.0f).metric(look::metric::kCapSize, 0.55f);
    b.metric(look::metric::kScaleWidth, 3.0f).metric(look::metric::kSegments, 24.0f);
    b.ink(look::ink::kLit, hex(0xff2fd5)).ink(look::ink::kGlow, hex(0xff2fd5)).ink(look::ink::kUnlit, hex(0x2a1d45));
    b.ink(look::ink::kMark, hex(0xffd6f7)).ink(look::ink::kCap, hex(0x150f27)).ink(look::ink::kEdge, hex(0x3a2a5e));
    b.theme.setColor(theme::kColorMeterLow, hex(0x2ff3ff));
    b.theme.setColor(theme::kColorMeterHigh, hex(0xff2fd5));
    return b.theme;
}

Theme phosphor() {
    // Secondary text a step lighter than the first green: a deuteranope read the placeholder in its
    // inset well at 4.49:1 on its pixels (§13).
    Builder b({hex(0x050806), hex(0x0a100c), hex(0x0f1812), hex(0xcaffc4), hex(0x7aa57f), hex(0x6dff5a), hex(0x3cffc0),
               hex(0xffb347), hex(0x1e3324)},
              4.0f, 1.0f, font(16.0f, 700.0f, 0.2f, true, 4.0f), font(10.0f, 600.0f, 0.18f, true), font(12.0f, 500.0f, 0.04f, false, 2.0f));
    b.part(look::part::kKnobCap, "flat").part(look::part::kKnobIndicator, "glow").part(look::part::kKnobScale, "ticks");
    b.part(look::part::kSliderTrack, "rail").part(look::part::kSliderThumb, "glow").part(look::part::kToggleShape, "lamp");
    b.part(look::part::kButtonShape, "outline").part(look::part::kPanelSurface, "paper").part(look::part::kPanelEdge, "line");
    b.part(look::part::kMeterStyle, "dots");
    b.part(look::part::kFieldShape, "inset").part(look::part::kDropdownMark, "triangle").part(look::part::kTabStyle, "box");
    b.part(look::part::kMenuHighlight, "bar").part(look::part::kMenuCheck, "dot").part(look::part::kTooltipShape, "box");
    b.part(look::part::kPopupFrame, "outline").part(look::part::kListRows, "rules").part(look::part::kListHeader, "rule");
    b.part(look::part::kScrollbarStyle, "glow");
    b.metric(look::metric::kLight, 0.85f).metric(look::metric::kGlowRadius, 4.0f).metric(look::metric::kTexture, 0.35f);
    b.metric(look::metric::kSegments, 31.0f).metric(look::metric::kScaleWidth, 3.0f).metric(look::metric::kCapSize, 0.6f);
    b.ink(look::ink::kMark, hex(0x9dff8a)).ink(look::ink::kLit, hex(0x6dff5a)).ink(look::ink::kGlow, hex(0x6dff5a));
    b.ink(look::ink::kCap, hex(0x0c140e)).ink(look::ink::kUnlit, hex(0x16261a)).ink(look::ink::kEdge, hex(0x2d5a35));
    b.ink(look::ink::kPointer, hex(0x9dff8a)).ink(look::ink::kKey, hex(0x0c140e));
    b.theme.setColor(theme::kColorMeterLow, hex(0x6dff5a));
    b.theme.setColor(theme::kColorMeterHigh, hex(0xd9ff5a));
    return b.theme;
}

Theme ultraviolet() {
    Builder b({hex(0x0a0414), hex(0x12072a), hex(0x1b0c3a), hex(0xf3e6ff), hex(0xa88ccc), hex(0xb537ff), hex(0xff2bd6),
               hex(0x2bf0ff), hex(0x3b1f6b)},
              12.0f, 1.0f, font(17.0f, 800.0f, 0.08f, true, 3.0f), font(10.5f, 700.0f, 0.1f, true), font(12.0f, 600.0f));
    b.part(look::part::kKnobCap, "disc").part(look::part::kKnobIndicator, "dot").part(look::part::kKnobScale, "dots");
    b.part(look::part::kSliderTrack, "fill").part(look::part::kSliderThumb, "none").part(look::part::kToggleShape, "lamp");
    b.part(look::part::kButtonShape, "outline").part(look::part::kPanelSurface, "noise").part(look::part::kPanelEdge, "glow");
    b.part(look::part::kMeterStyle, "dots");
    b.part(look::part::kFieldShape, "pill").part(look::part::kDropdownMark, "chevron").part(look::part::kTabStyle, "pill");
    b.part(look::part::kMenuHighlight, "fill").part(look::part::kMenuCheck, "dot").part(look::part::kTooltipShape, "pill");
    b.part(look::part::kPopupFrame, "outline").part(look::part::kListRows, "plain").part(look::part::kListHeader, "plain");
    b.part(look::part::kScrollbarStyle, "glow");
    b.metric(look::metric::kLight, 1.0f).metric(look::metric::kGlowRadius, 6.0f).metric(look::metric::kTexture, 0.3f);
    b.metric(look::metric::kCapSize, 0.62f).metric(look::metric::kScaleWidth, 3.5f).metric(look::metric::kSegments, 17.0f);
    b.ink(look::ink::kLit, hex(0xff2bd6)).ink(look::ink::kGlow, hex(0xb537ff)).ink(look::ink::kUnlit, hex(0x2a1450));
    b.ink(look::ink::kMark, hex(0x2bf0ff)).ink(look::ink::kPointer, hex(0x2bf0ff)).ink(look::ink::kCap, hex(0x1b0c3a));
    b.ink(look::ink::kPattern, hex(0xb537ff));
    // The selected pill a violet lighter than the field: on its own the raised violet left only the
    // pill's hairline to mark it (§13).
    b.ink(look::ink::kKey, hex(0x3a2466));
    return b.theme;
}

Theme glass() {
    // Smoked panes: clear glass over the scenery's cyan and orange would leave white type on light.
    Builder b({hex(0x0d1b2a), hex(0x0d1b2a, 0.5f), hex(0xffffff, 0.28f), hex(0xf4f8ff), hex(0xd6e2f5), hex(0x8fe0ff),
               hex(0xc0a6ff), hex(0xffd08a), hex(0xffffff, 0.35f)},
              18.0f, 1.0f, font(18.0f, 600.0f, 0.01f), font(11.5f, 500.0f, 0.04f), font(12.0f, 600.0f));
    b.part(look::part::kKnobCap, "glass").part(look::part::kKnobIndicator, "dot").part(look::part::kKnobScale, "ring");
    b.part(look::part::kSliderTrack, "groove").part(look::part::kSliderThumb, "glow").part(look::part::kToggleShape, "pill");
    b.part(look::part::kButtonShape, "glass").part(look::part::kPanelSurface, "glass").part(look::part::kPanelEdge, "bevel");
    b.part(look::part::kMeterStyle, "bar");
    b.part(look::part::kFieldShape, "glass").part(look::part::kDropdownMark, "chevron").part(look::part::kTabStyle, "pill");
    b.part(look::part::kMenuHighlight, "fill").part(look::part::kMenuCheck, "tick").part(look::part::kTooltipShape, "glass");
    b.part(look::part::kPopupFrame, "glass").part(look::part::kListRows, "plain").part(look::part::kListHeader, "plain");
    b.part(look::part::kScrollbarStyle, "overlay");
    b.metric(look::metric::kLight, 0.5f).metric(look::metric::kGlowRadius, 5.0f).metric(look::metric::kFrost, 14.0f);
    b.metric(look::metric::kSheen, 0.8f).metric(look::metric::kShadow, 0.35f).metric(look::metric::kShadowRadius, 12.0f);
    b.metric(look::metric::kShadowOffset, 6.0f).metric(look::metric::kCapSize, 0.66f);
    b.ink(look::ink::kLit, hex(0x9fe6ff)).ink(look::ink::kGlow, hex(0x9fe6ff)).ink(look::ink::kUnlit, hex(0xffffff, 0.18f));
    b.ink(look::ink::kMark, hex(0xffffff)).ink(look::ink::kCap, hex(0xffffff, 0.4f)).ink(look::ink::kEdge, hex(0xffffff, 0.45f));
    b.ink(look::ink::kKey, hex(0x0d1b2a, 0.45f)); // smoked, as the panes are: white type on a clear pill read 3.5:1 as rendered
    // Menus open on smoked glass too: on the clear raised ink their words stood 4.3:1, the
    // secondary ones 3.5:1, a highlighted row's 2.9:1 and the scroll thumb 2.3:1 (§14).
    b.ink(look::ink::kPopup, hex(0x0d1b2a, 0.45f));
    b.theme.setColor(theme::kColorMeterPeak, hex(0xffa3a8));
    return b.theme;
}

Theme holographic() {
    // Secondary text deep enough to hold against the pane's own shadow, which the glass frosts.
    Builder b({hex(0xe9ecf5), hex(0xffffff, 0.45f), hex(0xffffff), hex(0x1b1f3a), hex(0x3f4468), hex(0x7a5cff), hex(0x00d1c1),
               hex(0xff7ac8), hex(0xffffff)},
              16.0f, 1.0f, font(18.0f, 700.0f, 0.02f), font(10.5f, 600.0f, 0.12f, true), font(12.0f, 600.0f));
    b.part(look::part::kKnobCap, "glass").part(look::part::kKnobIndicator, "dot").part(look::part::kKnobScale, "segments");
    b.part(look::part::kSliderTrack, "line").part(look::part::kSliderThumb, "disc").part(look::part::kToggleShape, "pill");
    b.part(look::part::kButtonShape, "glass").part(look::part::kPanelSurface, "glass").part(look::part::kPanelEdge, "glow");
    b.part(look::part::kMeterStyle, "segments");
    // A highlighted row marked by a lit bar: on glass the tint's ground is whatever lies behind, and a
    // tritanope lost the tint alone (§13).
    b.part(look::part::kFieldShape, "glass").part(look::part::kDropdownMark, "arrows").part(look::part::kTabStyle, "segmented");
    b.part(look::part::kMenuHighlight, "bar").part(look::part::kMenuCheck, "tick").part(look::part::kTooltipShape, "glass");
    b.part(look::part::kPopupFrame, "glass").part(look::part::kListRows, "stripes").part(look::part::kListHeader, "plain");
    b.part(look::part::kScrollbarStyle, "overlay");
    b.metric(look::metric::kLight, 0.45f).metric(look::metric::kGlowRadius, 4.0f).metric(look::metric::kFrost, 16.0f);
    b.metric(look::metric::kSheen, 0.9f).metric(look::metric::kShadow, 0.2f).metric(look::metric::kShadowRadius, 10.0f);
    b.metric(look::metric::kCapSize, 0.62f).metric(look::metric::kSegments, 19.0f);
    // A deeper violet than the accent: a protanope sees a blue-violet lighter than typical eyes do,
    // and the accent's own stood 2.7:1 from its ghost for them.
    b.ink(look::ink::kLit, hex(0x6447e0)).ink(look::ink::kGlow, hex(0x00d1c1)).ink(look::ink::kUnlit, hex(0x1b1f3a, 0.12f));
    b.ink(look::ink::kMark, hex(0x1b1f3a)).ink(look::ink::kCap, hex(0xffffff, 0.5f)).ink(look::ink::kKey, hex(0xffffff, 0.45f));
    b.ink(look::ink::kEdge, hex(0xffffff, 0.8f));
    // Segments on pale glass: each colour lit against its own ghost, so the inks run deep.
    b.theme.setColor(theme::kColorMeterLow, hex(0x008278));
    b.theme.setColor(theme::kColorMeterHigh, hex(0xa14a7e));
    b.theme.setColor(theme::kColorMeterPeak, hex(0xc43333));
    return b.theme;
}

Theme laboratory() {
    Builder b({hex(0xd8d0b8), hex(0xefe7d2), hex(0x2a2622), hex(0x221e1a), hex(0x544e43), hex(0xb8321e), hex(0x1f5f8b),
               hex(0xd99a1a), hex(0x8c826d)},
              3.0f, 1.0f, font(15.0f, 700.0f, 0.16f, true), font(9.5f, 650.0f, 0.12f, true), font(11.0f, 500.0f, 0.02f));
    b.part(look::part::kKnobCap, "fluted").part(look::part::kKnobIndicator, "line").part(look::part::kKnobScale, "ticks");
    b.part(look::part::kSliderTrack, "rail").part(look::part::kSliderThumb, "cap").part(look::part::kToggleShape, "lever");
    b.part(look::part::kButtonShape, "key").part(look::part::kPanelSurface, "paper").part(look::part::kPanelEdge, "double");
    b.part(look::part::kMeterStyle, "segments");
    b.part(look::part::kFieldShape, "inset").part(look::part::kDropdownMark, "triangle").part(look::part::kTabStyle, "folder");
    b.part(look::part::kMenuHighlight, "outline").part(look::part::kMenuCheck, "tick").part(look::part::kTooltipShape, "card");
    // Menus open on the printed card itself, as a panel: the raised ink is bakelite.
    b.part(look::part::kPopupFrame, "panel").part(look::part::kListRows, "rules").part(look::part::kListHeader, "band");
    b.part(look::part::kScrollbarStyle, "rail");
    // Fields and tooltips on cream card: the raised ink here is dark bakelite, under which dark type would vanish.
    b.ink(look::ink::kWell, hex(0xf1ead6)).ink(look::ink::kTip, hex(0xf6f0de));
    b.metric(look::metric::kShadow, 0.4f).metric(look::metric::kShadowRadius, 3.0f).metric(look::metric::kShadowOffset, 2.0f);
    b.metric(look::metric::kSheen, 0.7f).metric(look::metric::kCapSize, 0.62f).metric(look::metric::kScaleWidth, 3.0f);
    b.metric(look::metric::kSegments, 21.0f).metric(look::metric::kTexture, 0.4f);
    b.ink(look::ink::kCap, hex(0x1f1b18)).ink(look::ink::kPointer, hex(0xf3ecd9)).ink(look::ink::kMark, hex(0x2a2520));
    // An oxblood ink deeper than the accent: a deuteranope sees red lighter than typical eyes do, and
    // the accent stood 2.8:1 from the printed track for them.
    b.ink(look::ink::kLit, hex(0xa02a18)).ink(look::ink::kUnlit, hex(0xc6bdaa)).ink(look::ink::kEdge, hex(0x6d6553));
    b.ink(look::ink::kKey, hex(0xe9e1cc)).ink(look::ink::kPattern, hex(0x8c826d));
    b.theme.setColor(theme::kColorMeterLow, hex(0x1f5f8b));
    b.theme.setColor(theme::kColorMeterHigh, hex(0x8a6010)); // ochre ink: amber is too pale to print on cream
    b.theme.setColor(theme::kColorMeterPeak, hex(0xb8321e));
    return b.theme;
}

Theme digital() {
    // Secondary text a step lighter than the first grey: on the band a list's titles sit on it
    // stood 4.1:1 (§14).
    Builder b({hex(0x151618), hex(0x1f2124), hex(0x2b2e33), hex(0xe8e3d8), hex(0x9aa0a8), hex(0xff3b2f), hex(0xffb000),
               hex(0x39d353), hex(0x3d4148)},
              2.0f, 1.0f, font(14.0f, 800.0f, 0.22f, true), font(9.5f, 700.0f, 0.16f, true), font(12.0f, 600.0f, 0.08f, false, 1.5f));
    b.part(look::part::kKnobCap, "flat").part(look::part::kKnobIndicator, "line").part(look::part::kKnobScale, "segments");
    b.part(look::part::kSliderTrack, "segments").part(look::part::kSliderThumb, "none").part(look::part::kToggleShape, "lamp");
    b.part(look::part::kButtonShape, "key").part(look::part::kPanelSurface, "grid").part(look::part::kPanelEdge, "line");
    b.part(look::part::kMeterStyle, "segments");
    b.part(look::part::kFieldShape, "box").part(look::part::kDropdownMark, "arrows").part(look::part::kTabStyle, "segmented");
    b.ink(look::ink::kWell, hex(0x1b1c1f)); // a display window darker than the panel, as an LCD's is
    b.part(look::part::kMenuHighlight, "bar").part(look::part::kMenuCheck, "bar").part(look::part::kTooltipShape, "box");
    b.part(look::part::kPopupFrame, "panel").part(look::part::kListRows, "stripes").part(look::part::kListHeader, "band");
    b.part(look::part::kScrollbarStyle, "groove");
    b.metric(look::metric::kLight, 0.7f).metric(look::metric::kGlowRadius, 3.0f).metric(look::metric::kCapSize, 0.58f);
    b.metric(look::metric::kScaleWidth, 3.0f).metric(look::metric::kSegments, 15.0f).metric(look::metric::kTexture, 0.3f);
    b.metric(look::metric::kTexturePeriod, 8.0f);
    b.ink(look::ink::kLit, hex(0xff3b2f)).ink(look::ink::kGlow, hex(0xff3b2f)).ink(look::ink::kUnlit, hex(0x3a1a18));
    b.ink(look::ink::kCap, hex(0x2b2e33)).ink(look::ink::kKey, hex(0x34383e)).ink(look::ink::kMark, hex(0xe8e3d8));
    b.ink(look::ink::kPattern, hex(0x2b2f35));
    b.theme.setColor(theme::kColorMeterLow, hex(0x39d353));
    b.theme.setColor(theme::kColorMeterHigh, hex(0xffb000));
    // The peak's LED a little toward orange: the ring's red lit at 2.8:1 from its dark cell for a protanope.
    b.theme.setColor(theme::kColorMeterPeak, hex(0xff5a46));
    return b.theme;
}

Theme industrial() {
    // Secondary text a step lighter than the first grey: on the band a list's titles sit on it
    // stood 4.0:1 (§14).
    Builder b({hex(0x1c1d1f), hex(0x2a2c2f), hex(0x3b3e42), hex(0xf1efe8), hex(0xc4c4be), hex(0xffc21a), hex(0xff5a1f),
               hex(0x5ac8fa), hex(0x4d5055)},
              2.0f, 2.0f, font(16.0f, 900.0f, 0.12f, true), font(10.5f, 800.0f, 0.1f, true), font(12.0f, 700.0f));
    b.part(look::part::kKnobCap, "polygon").part(look::part::kKnobIndicator, "notch").part(look::part::kKnobScale, "ticks");
    b.part(look::part::kSliderTrack, "groove").part(look::part::kSliderThumb, "cap").part(look::part::kToggleShape, "lever");
    b.part(look::part::kButtonShape, "raised").part(look::part::kPanelSurface, "brushed").part(look::part::kPanelEdge, "bevel");
    b.part(look::part::kMeterStyle, "segments");
    b.part(look::part::kFieldShape, "inset").part(look::part::kDropdownMark, "triangle").part(look::part::kTabStyle, "box");
    b.part(look::part::kMenuHighlight, "bar").part(look::part::kMenuCheck, "bar").part(look::part::kTooltipShape, "box");
    b.part(look::part::kPopupFrame, "panel").part(look::part::kListRows, "stripes").part(look::part::kListHeader, "band");
    b.part(look::part::kScrollbarStyle, "groove");
    b.metric(look::metric::kShadow, 0.5f).metric(look::metric::kShadowRadius, 3.0f).metric(look::metric::kShadowOffset, 2.0f);
    b.metric(look::metric::kSheen, 0.5f).metric(look::metric::kCapSize, 0.6f).metric(look::metric::kScaleWidth, 4.0f);
    b.metric(look::metric::kSegments, 11.0f).metric(look::metric::kTexture, 0.6f);
    // A darker nut, so the hazard-yellow notch stands from it for every eye: a protanope saw it 2.8:1
    // on the lighter steel.
    b.ink(look::ink::kCap, hex(0x5a5e64)).ink(look::ink::kPointer, hex(0xffc21a)).ink(look::ink::kMark, hex(0xd9d6cc));
    b.ink(look::ink::kLit, hex(0xffc21a)).ink(look::ink::kUnlit, hex(0x3e4146)).ink(look::ink::kKey, hex(0x4a4e54));
    b.ink(look::ink::kEdge, hex(0x151617)).ink(look::ink::kPattern, hex(0x000000));
    // Warning lamps lighter than the palette's: a protanope saw its orange and red at 2.4:1.
    b.theme.setColor(theme::kColorMeterLow, hex(0xffc21a));
    b.theme.setColor(theme::kColorMeterHigh, hex(0xff8a3d));
    b.theme.setColor(theme::kColorMeterPeak, hex(0xff6b5e));
    return b.theme;
}

Theme brut() {
    Builder b({hex(0xefe9dc), hex(0xf7f2e6), hex(0xf2d15c), hex(0x151311), hex(0x4d463f), hex(0xd6281f), hex(0x1b4fa0),
               hex(0x1f7a3a), hex(0x151311)},
              0.0f, 2.0f, font(22.0f, 900.0f, -0.02f), font(12.0f, 800.0f, 0.02f, true), font(13.0f, 700.0f));
    b.part(look::part::kKnobCap, "sketch").part(look::part::kKnobIndicator, "line").part(look::part::kKnobScale, "none");
    b.part(look::part::kSliderTrack, "fill").part(look::part::kSliderThumb, "bar").part(look::part::kToggleShape, "slide");
    b.part(look::part::kButtonShape, "sketch").part(look::part::kPanelSurface, "paper").part(look::part::kPanelEdge, "rough");
    b.part(look::part::kMeterStyle, "bar");
    b.part(look::part::kFieldShape, "sketch").part(look::part::kDropdownMark, "chevron").part(look::part::kTabStyle, "underline");
    b.part(look::part::kMenuHighlight, "outline").part(look::part::kMenuCheck, "tick").part(look::part::kTooltipShape, "sketch");
    b.part(look::part::kPopupFrame, "sketch").part(look::part::kListRows, "rules").part(look::part::kListHeader, "rule");
    b.part(look::part::kScrollbarStyle, "sketch");
    b.metric(look::metric::kRoughness, 0.9f).metric(look::metric::kCapSize, 0.85f).metric(look::metric::kScaleWidth, 5.0f);
    b.metric(look::metric::kTexture, 0.7f);
    b.ink(look::ink::kCap, hex(0xf2d15c)).ink(look::ink::kMark, hex(0x151311)).ink(look::ink::kPointer, hex(0x151311));
    // The paint deeper than the accent where it fills a track: a deuteranope sees red lighter than
    // typical eyes do, and the accent stood 2.8:1 from the raw paper for them.
    b.ink(look::ink::kLit, hex(0xb8221a)).ink(look::ink::kUnlit, hex(0xd9d1bf)).ink(look::ink::kKey, hex(0xf7f2e6));
    b.ink(look::ink::kEdge, hex(0x151311));
    b.theme.setColor(theme::kColorMeterLow, hex(0x1b4fa0));
    b.theme.setColor(theme::kColorMeterHigh, hex(0xb8221a));
    b.theme.setColor(theme::kColorMeterPeak, hex(0xb8221a));
    return b.theme;
}

Theme street() {
    Builder b({hex(0x3a3b3d), hex(0x4a4b4e), hex(0x1d1d1f), hex(0xffffff), hex(0xf0f0f0), hex(0xff2e88), hex(0xc6ff00),
               hex(0x00e5ff), hex(0x111111)},
              6.0f, 2.0f, font(22.0f, 900.0f, -0.02f, true), font(11.0f, 900.0f, 0.04f, true), font(13.0f, 800.0f));
    b.part(look::part::kKnobCap, "soft").part(look::part::kKnobIndicator, "dot").part(look::part::kKnobScale, "arc");
    b.part(look::part::kSliderTrack, "fill").part(look::part::kSliderThumb, "none").part(look::part::kToggleShape, "rocker");
    b.part(look::part::kButtonShape, "sticker").part(look::part::kPanelSurface, "noise").part(look::part::kPanelEdge, "none");
    b.part(look::part::kMeterStyle, "segments");
    b.part(look::part::kFieldShape, "box").part(look::part::kDropdownMark, "triangle").part(look::part::kTabStyle, "pill");
    b.part(look::part::kMenuHighlight, "fill").part(look::part::kMenuCheck, "dot").part(look::part::kTooltipShape, "card");
    b.part(look::part::kPopupFrame, "sketch").part(look::part::kListRows, "plain").part(look::part::kListHeader, "plain");
    b.part(look::part::kScrollbarStyle, "sketch");
    b.metric(look::metric::kLight, 0.3f).metric(look::metric::kGlowRadius, 6.0f).metric(look::metric::kShadow, 0.6f);
    b.metric(look::metric::kShadowRadius, 2.0f).metric(look::metric::kShadowOffset, 3.0f).metric(look::metric::kCapSize, 0.66f);
    b.metric(look::metric::kScaleWidth, 6.0f).metric(look::metric::kTexture, 0.8f).metric(look::metric::kTilt, 0.06f);
    // The arc sprayed a lighter pink than the stickers, so it reads on concrete, protanopes'
    // eyes included (they saw the first pink at 2.8:1); the stickers a deeper one, so white type
    // reads on them.
    b.ink(look::ink::kCap, hex(0x1d1d1f)).ink(look::ink::kPointer, hex(0xc6ff00)).ink(look::ink::kLit, hex(0xff8cc2));
    b.ink(look::ink::kGlow, hex(0xff2e88)).ink(look::ink::kUnlit, hex(0x2a2a2c)).ink(look::ink::kPattern, hex(0x5a5b5e));
    b.ink(look::ink::kKey, hex(0xb81f60));
    // A highlighted row lighter than the concrete as well as pinker: a mauve as dark as the panel was
    // a hue alone, and protanopes and deuteranopes lost it. Black outlines: the sticker pink is all
    // hue on concrete to a deuteranope, and the selected tab's outline marks it (§13).
    b.ink(look::ink::kHighlight, hex(0x8e5c86)).ink(look::ink::kEdge, hex(0x000000));
    b.theme.setColor(theme::kColorMeterPeak, hex(0xffa0a0));
    return b.theme;
}

Theme psychedelic() {
    Builder b({hex(0x1a0b2e), hex(0x2b1150), hex(0xff8a00), hex(0xfff4d6), hex(0xf2c6ff), hex(0xff3cac), hex(0x2bd2ff),
               hex(0xfbd72b), hex(0x7a2cff)},
              20.0f, 2.0f, font(20.0f, 900.0f, 0.04f), font(10.5f, 800.0f, 0.1f, true), font(12.0f, 700.0f));
    b.part(look::part::kKnobCap, "dome").part(look::part::kKnobIndicator, "dot").part(look::part::kKnobScale, "dots");
    b.part(look::part::kSliderTrack, "fill").part(look::part::kSliderThumb, "disc").part(look::part::kToggleShape, "pill");
    b.part(look::part::kButtonShape, "pill").part(look::part::kPanelSurface, "noise").part(look::part::kPanelEdge, "glow");
    b.part(look::part::kMeterStyle, "dots");
    b.part(look::part::kFieldShape, "pill").part(look::part::kDropdownMark, "chevron").part(look::part::kTabStyle, "pill");
    b.part(look::part::kMenuHighlight, "fill").part(look::part::kMenuCheck, "dot").part(look::part::kTooltipShape, "pill");
    b.part(look::part::kPopupFrame, "card").part(look::part::kListRows, "stripes").part(look::part::kListHeader, "plain");
    b.part(look::part::kScrollbarStyle, "glow");
    b.metric(look::metric::kLight, 0.6f).metric(look::metric::kGlowRadius, 5.0f).metric(look::metric::kSheen, 0.6f);
    // A violet tooltip and violet menus: the raised ink is the orange of the domes.
    b.ink(look::ink::kTip, hex(0x3a1670)).ink(look::ink::kPopup, hex(0x3a1670));
    b.metric(look::metric::kCapSize, 0.64f).metric(look::metric::kScaleWidth, 4.0f).metric(look::metric::kSegments, 15.0f);
    b.metric(look::metric::kTexture, 0.9f).metric(look::metric::kTexturePeriod, 60.0f);
    b.ink(look::ink::kCap, hex(0xff8a00)).ink(look::ink::kLit, hex(0x2bd2ff)).ink(look::ink::kGlow, hex(0xff3cac));
    b.ink(look::ink::kUnlit, hex(0x4a1d80)).ink(look::ink::kPointer, hex(0x1a0b2e)).ink(look::ink::kPattern, hex(0xff3cac));
    // Pills deep enough for white type as a deuteranope sees them (4.2:1 on the last pink), and a
    // coral peak a protanope still sees lit.
    b.ink(look::ink::kKey, hex(0x8c1c5e));
    b.theme.setColor(theme::kColorMeterPeak, hex(0xff7070));
    // A highlighted row well lighter than the violet field: a protanope lost the old one's hue (§13).
    b.ink(look::ink::kHighlight, hex(0x7a3aa8));
    return b.theme;
}

Theme organic() {
    Builder b({hex(0x0c1f1c), hex(0x12302b), hex(0x1d4a42), hex(0xe8fff6), hex(0xa9d4c4), hex(0x5dffb4), hex(0xffd166),
               hex(0xff7ab6), hex(0x2c5c52)},
              22.0f, 1.0f, font(18.0f, 600.0f, 0.02f), font(11.0f, 500.0f, 0.04f), font(12.0f, 500.0f));
    b.part(look::part::kKnobCap, "soft").part(look::part::kKnobIndicator, "dot").part(look::part::kKnobScale, "dots");
    b.part(look::part::kSliderTrack, "groove").part(look::part::kSliderThumb, "glow").part(look::part::kToggleShape, "pill");
    b.part(look::part::kButtonShape, "pill").part(look::part::kPanelSurface, "cells").part(look::part::kPanelEdge, "glow");
    b.part(look::part::kMeterStyle, "dots");
    b.part(look::part::kFieldShape, "pill").part(look::part::kDropdownMark, "chevron").part(look::part::kTabStyle, "pill");
    b.part(look::part::kMenuHighlight, "fill").part(look::part::kMenuCheck, "dot").part(look::part::kTooltipShape, "pill");
    b.part(look::part::kPopupFrame, "card").part(look::part::kListRows, "plain").part(look::part::kListHeader, "plain");
    b.part(look::part::kScrollbarStyle, "groove");
    b.metric(look::metric::kLight, 0.55f).metric(look::metric::kGlowRadius, 5.0f).metric(look::metric::kShadow, 0.4f);
    b.metric(look::metric::kShadowRadius, 8.0f).metric(look::metric::kShadowOffset, 3.0f).metric(look::metric::kCapSize, 0.66f);
    b.metric(look::metric::kSegments, 13.0f).metric(look::metric::kTexture, 0.35f).metric(look::metric::kTexturePeriod, 30.0f);
    b.ink(look::ink::kCap, hex(0x1f5248)).ink(look::ink::kLit, hex(0x5dffb4)).ink(look::ink::kGlow, hex(0x5dffb4));
    // The membrane's walls a darker green than the light: seen under the type, not across it, by
    // every eye (a deuteranope read the menu's rows at 4.41:1 over the first walls). Pills a green
    // lighter than the membrane, so the selected tab stands out by its face (§13).
    b.ink(look::ink::kUnlit, hex(0x1a3d36)).ink(look::ink::kPattern, hex(0x369872)).ink(look::ink::kKey, hex(0x225a4d));
    // A coral peak: the palette's red stood 2.4:1 from its spore for a protanope.
    b.theme.setColor(theme::kColorMeterPeak, hex(0xff7a7a));
    return b.theme;
}

Theme luxury() {
    Builder b({hex(0x0f0f10), hex(0x161617), hex(0x1e1e20), hex(0xefe8da), hex(0x9a9489), hex(0xc9a86a), hex(0x8a8f98),
               hex(0xe2d3b0), hex(0x2e2d2b)},
              4.0f, 1.0f, font(18.0f, 300.0f, 0.32f, true), font(9.5f, 500.0f, 0.28f, true), font(12.0f, 300.0f, 0.08f));
    b.part(look::part::kKnobCap, "machined").part(look::part::kKnobIndicator, "notch").part(look::part::kKnobScale, "ticks");
    b.part(look::part::kSliderTrack, "line").part(look::part::kSliderThumb, "bar").part(look::part::kToggleShape, "pill");
    b.part(look::part::kButtonShape, "outline").part(look::part::kPanelSurface, "gradient").part(look::part::kPanelEdge, "line");
    b.part(look::part::kMeterStyle, "bar");
    b.part(look::part::kFieldShape, "underline").part(look::part::kDropdownMark, "chevron").part(look::part::kTabStyle, "underline");
    b.part(look::part::kMenuHighlight, "outline").part(look::part::kMenuCheck, "tick").part(look::part::kTooltipShape, "box");
    b.part(look::part::kPopupFrame, "outline").part(look::part::kListRows, "rules").part(look::part::kListHeader, "rule");
    b.part(look::part::kScrollbarStyle, "rail");
    b.metric(look::metric::kShadow, 0.6f).metric(look::metric::kShadowRadius, 10.0f).metric(look::metric::kShadowOffset, 5.0f);
    b.metric(look::metric::kSheen, 0.6f).metric(look::metric::kCapSize, 0.72f).metric(look::metric::kScaleWidth, 2.0f);
    b.metric(look::metric::kSegments, 41.0f).metric(look::metric::kTexture, 0.3f);
    b.ink(look::ink::kCap, hex(0x45433f)).ink(look::ink::kPointer, hex(0xd4b476)).ink(look::ink::kMark, hex(0x8a857c));
    b.ink(look::ink::kLit, hex(0xc9a86a)).ink(look::ink::kUnlit, hex(0x2a2926)).ink(look::ink::kKey, hex(0x161617));
    b.ink(look::ink::kEdge, hex(0x3a3630));
    b.theme.setColor(theme::kColorMeterLow, hex(0x8a8f98));
    b.theme.setColor(theme::kColorMeterHigh, hex(0xc9a86a));
    // A muted coral peak: the palette's red stood 2.8:1 from the dark track for a protanope.
    b.theme.setColor(theme::kColorMeterPeak, hex(0xf2766b));
    return b.theme;
}

Theme toy() {
    Builder b({hex(0x2d6cdf), hex(0x2458c8), hex(0xffd23f), hex(0xffffff), hex(0xdce8ff), hex(0xff4d4d), hex(0x3ddc97),
               hex(0xffd23f), hex(0x1b4fb3)},
              18.0f, 0.0f, font(22.0f, 900.0f, 0.01f), font(11.5f, 800.0f, 0.04f, true), font(13.0f, 800.0f));
    b.part(look::part::kKnobCap, "soft").part(look::part::kKnobIndicator, "dot").part(look::part::kKnobScale, "none");
    b.part(look::part::kSliderTrack, "fill").part(look::part::kSliderThumb, "disc").part(look::part::kToggleShape, "slide");
    b.part(look::part::kButtonShape, "pill").part(look::part::kPanelSurface, "flat").part(look::part::kPanelEdge, "none");
    b.part(look::part::kMeterStyle, "segments");
    b.part(look::part::kFieldShape, "pill").part(look::part::kDropdownMark, "triangle").part(look::part::kTabStyle, "segmented");
    // Deep blue under white type: fields, tooltips and menus; the raised ink is the yellow of the caps.
    b.ink(look::ink::kWell, hex(0x1d49a8)).ink(look::ink::kTip, hex(0x173d8f)).ink(look::ink::kPopup, hex(0x173d8f));
    b.part(look::part::kMenuHighlight, "fill").part(look::part::kMenuCheck, "dot").part(look::part::kTooltipShape, "pill");
    b.part(look::part::kPopupFrame, "card").part(look::part::kListRows, "stripes").part(look::part::kListHeader, "band");
    b.part(look::part::kScrollbarStyle, "groove");
    b.metric(look::metric::kShadow, 0.5f).metric(look::metric::kShadowRadius, 1.5f).metric(look::metric::kShadowOffset, 4.0f);
    b.metric(look::metric::kSheen, 0.4f).metric(look::metric::kCapSize, 0.9f).metric(look::metric::kScaleWidth, 6.0f);
    // Red on blue is all hue and no light, so the fills are yellow; the red dot sits on the yellow cap.
    b.ink(look::ink::kCap, hex(0xffd23f)).ink(look::ink::kPointer, hex(0xb81d1d)).ink(look::ink::kLit, hex(0xffd23f));
    // A red pill deep enough for white type on its lit top when hovered, as a deuteranope sees it
    // too (4.4:1 on the last red).
    b.ink(look::ink::kUnlit, hex(0x1f58c4)).ink(look::ink::kKey, hex(0x9c1a1a)).ink(look::ink::kEdge, hex(0x1b4fb3));
    b.theme.setColor(theme::kColorMeterLow, hex(0x5ef2b0));
    b.theme.setColor(theme::kColorMeterHigh, hex(0xffd23f));
    b.theme.setColor(theme::kColorMeterPeak, hex(0xffd2d2));
    // A highlighted row in deep blue: purple on blue is a hue a red-green dichromat cannot see (§13).
    // Deeper than the first navy, which stood out from the blue panel menus once opened on but only
    // 4.4 apart from the deep blue a list and a menu's card now are (§14).
    b.ink(look::ink::kHighlight, hex(0x0b1d4d));
    return b.theme;
}

Theme blueprint() {
    // White type, so that a pressed outline button's lit face still carries it, on a blue a little
    // deeper than drafting blue: a protanope sees blue lighter than typical eyes do, and read the
    // pressed button's word at 4.4:1 on the first one.
    Builder b({hex(0x0f3b7a), hex(0x10418a), hex(0x10418a), hex(0xffffff), hex(0xc3dbf7), hex(0xffffff), hex(0x9cc2f0),
               hex(0xffd24a), hex(0xe6f1ff)},
              0.0f, 1.0f, font(15.0f, 500.0f, 0.2f, true), font(9.5f, 500.0f, 0.16f, true), font(11.0f, 400.0f, 0.06f));
    b.part(look::part::kKnobCap, "none").part(look::part::kKnobIndicator, "needle").part(look::part::kKnobScale, "ticks");
    b.part(look::part::kSliderTrack, "rail").part(look::part::kSliderThumb, "bar").part(look::part::kToggleShape, "slide");
    b.part(look::part::kButtonShape, "outline").part(look::part::kPanelSurface, "grid").part(look::part::kPanelEdge, "double");
    b.part(look::part::kMeterStyle, "segments");
    b.part(look::part::kFieldShape, "underline").part(look::part::kDropdownMark, "arrows").part(look::part::kTabStyle, "box");
    b.part(look::part::kMenuHighlight, "outline").part(look::part::kMenuCheck, "tick").part(look::part::kTooltipShape, "box");
    b.part(look::part::kPopupFrame, "outline").part(look::part::kListRows, "rules").part(look::part::kListHeader, "rule");
    b.part(look::part::kScrollbarStyle, "rail");
    b.metric(look::metric::kCapSize, 0.5f).metric(look::metric::kScaleWidth, 2.5f).metric(look::metric::kSegments, 31.0f);
    b.metric(look::metric::kTexture, 0.5f).metric(look::metric::kTexturePeriod, 12.0f);
    b.ink(look::ink::kMark, hex(0xe6f1ff)).ink(look::ink::kPointer, hex(0xffffff)).ink(look::ink::kLit, hex(0xffffff));
    b.ink(look::ink::kUnlit, hex(0xe6f1ff, 0.3f)).ink(look::ink::kCap, hex(0x10418a)).ink(look::ink::kEdge, hex(0xe6f1ff));
    // A grid that stays behind the lettering, a pressed outline button's lit face included.
    b.ink(look::ink::kPattern, hex(0x3a6fb8)).ink(look::ink::kKey, hex(0x10418a));
    b.theme.setColor(theme::kColorMeterLow, hex(0xe6f1ff));
    b.theme.setColor(theme::kColorMeterHigh, hex(0xffd24a));
    b.theme.setColor(theme::kColorMeterPeak, hex(0xffa8a8));
    return b.theme;
}

Theme surreal() {
    // Milky glass: a clear pane would put the type on the dusk's darkest violet.
    Builder b({hex(0xf6c7b8), hex(0xfff6e9, 0.85f), hex(0xfff6e9), hex(0x2e2140), hex(0x4a3a5c), hex(0x6b4bff), hex(0xff6f91),
               hex(0x2ec4b6), hex(0xffffff, 0.6f)},
              28.0f, 1.0f, font(20.0f, 300.0f, 0.1f), font(11.0f, 400.0f, 0.12f), font(12.0f, 300.0f));
    b.part(look::part::kKnobCap, "dome").part(look::part::kKnobIndicator, "dot").part(look::part::kKnobScale, "ring");
    b.part(look::part::kSliderTrack, "line").part(look::part::kSliderThumb, "disc").part(look::part::kToggleShape, "lamp");
    b.part(look::part::kButtonShape, "sticker").part(look::part::kPanelSurface, "glass").part(look::part::kPanelEdge, "none");
    b.part(look::part::kMeterStyle, "dots");
    // A highlighted row and the selected tab marked by lit bars: the glass shows whatever lies behind
    // it, and on it a tritanope lost a tinted row, and a cream pill marked nothing (§13).
    b.part(look::part::kFieldShape, "glass").part(look::part::kDropdownMark, "chevron").part(look::part::kTabStyle, "underline");
    b.part(look::part::kMenuHighlight, "bar").part(look::part::kMenuCheck, "dot").part(look::part::kTooltipShape, "card");
    // A solid thumb on a rail: one laid on part transparent stood 2.8:1 where the milky pane is
    // darkest, over its own shadow (§14).
    b.part(look::part::kPopupFrame, "card").part(look::part::kListRows, "plain").part(look::part::kListHeader, "plain");
    b.part(look::part::kScrollbarStyle, "rail");
    // Shadows cast down, short enough to stop above the values beneath each knob.
    b.metric(look::metric::kShadow, 0.55f).metric(look::metric::kShadowRadius, 6.0f).metric(look::metric::kShadowOffset, 9.0f);
    b.theme.setColor(theme::kColorShadow, hex(0x3b2a4a));
    b.metric(look::metric::kLight, 0.3f).metric(look::metric::kFrost, 18.0f).metric(look::metric::kSheen, 0.9f);
    b.metric(look::metric::kCapSize, 0.8f).metric(look::metric::kTilt, -0.08f);
    b.ink(look::ink::kCap, hex(0xfff6e9)).ink(look::ink::kLit, hex(0x5236e0)).ink(look::ink::kGlow, hex(0xff6f91));
    b.ink(look::ink::kUnlit, hex(0x3b2a4a, 0.18f)).ink(look::ink::kMark, hex(0x3b2a4a));
    // Dots on pale glass: each lit against its own ghost, so the inks run deep.
    b.theme.setColor(theme::kColorMeterLow, hex(0x9c4258));
    b.theme.setColor(theme::kColorMeterHigh, hex(0x176a62));
    b.theme.setColor(theme::kColorMeterPeak, hex(0xa82e2e));
    return b.theme;
}

} // namespace

std::string_view systemName(System system) noexcept {
    static constexpr std::array<std::string_view, static_cast<std::size_t>(System::Count)> kNames{
        "Classic Dark", "Bright Studio",    "Neon",          "Glow in the Dark", "Ultraviolet", "Glass",
        "Holographic",  "Retro Laboratory", "Retro Digital", "Industrial",       "Art Brut",    "Street",
        "Psychedelic",  "Bio-Organic",      "Minimal Luxury", "Toy",             "Blueprint",   "Surreal"};
    const auto i = static_cast<std::size_t>(system);
    return i < kNames.size() ? kNames[i] : std::string_view("Classic Dark");
}

namespace {

constexpr std::array<std::string_view, static_cast<std::size_t>(System::Count)> kIds{
    "classic", "studio",      "neon",    "phosphor", "ultraviolet", "glass",     "holographic", "laboratory", "digital",
    "industrial", "brut",     "street",  "psychedelic", "organic",  "luxury",    "toy",         "blueprint",  "surreal"};

} // namespace

std::string_view systemId(System system) noexcept {
    const auto i = static_cast<std::size_t>(system);
    return i < kIds.size() ? kIds[i] : kIds[0];
}

std::optional<System> systemWithId(std::string_view id) noexcept {
    for (std::size_t i = 0; i < kIds.size(); ++i) {
        if (kIds[i] == id) {
            return static_cast<System>(i);
        }
    }
    return std::nullopt;
}

namespace {

/// What a system's editor stands on (§16): its scenery, under a veil of `veil` at `amount`. Each
/// veil is the least that keeps words, secondary text included, at 4.5:1 and a lit part at 3:1 on
/// every pixel of the scenery, for every kind of eyes, measured on the pixels with a little to
/// spare (ui_words_read_on_every_system_s_ground). A system that needs none has none.
struct Ground {
    System system;
    std::uint32_t veil;
    float amount;
};
constexpr std::array<Ground, 9> kGrounds{{
    {System::Laboratory, 0xefe7d2, 0.24f},  // its cream card over the printed noise
    {System::Digital, 0x151618, 0.21f},     // the grid's lines, drawn crisp at 200 %, under the lit red
    {System::Industrial, 0x1c1d1f, 0.74f},  // the hazard bands, which no word reads on, as worn paint
    {System::Brut, 0xefe9dc, 0.75f},        // its paper over the paint, which ink and the red cannot be read on
    {System::Street, 0x232325, 0.34f},      // darker concrete under the sprayed pink
    {System::Psychedelic, 0x1a0b2e, 0.19f}, // its violet over the orange field
    // A blue deeper than Toy's own: its secondary text stands 3.5:1 even on the plain blue.
    {System::Toy, 0x173670, 0.45f},
    {System::Blueprint, 0x0f3b7a, 0.35f},   // its blue over the fine grid
    {System::Surreal, 0xfff6e9, 0.46f},     // milk over the dusk, where the violet lit part could not be seen
}};

void standOnScenery(Theme& theme, System system) {
    if (system == System::Classic || system == System::Count) {
        return;
    }
    theme.setName(look::kGround, kSceneryLook);
    theme.setName(kScenery, systemId(system));
    for (const Ground& g : kGrounds) {
        if (g.system == system) {
            theme.setColor(kVeil, hex(g.veil));
            theme.setMetric(kVeilAmount, g.amount);
        }
    }
}

Theme designedTheme(System system) {
    switch (system) {
    case System::Classic:
    case System::Count:
        break;
    case System::Studio:
        return studio();
    case System::Neon:
        return neon();
    case System::Phosphor:
        return phosphor();
    case System::Ultraviolet:
        return ultraviolet();
    case System::Glass:
        return glass();
    case System::Holographic:
        return holographic();
    case System::Laboratory:
        return laboratory();
    case System::Digital:
        return digital();
    case System::Industrial:
        return industrial();
    case System::Brut:
        return brut();
    case System::Street:
        return street();
    case System::Psychedelic:
        return psychedelic();
    case System::Organic:
        return organic();
    case System::Luxury:
        return luxury();
    case System::Toy:
        return toy();
    case System::Blueprint:
        return blueprint();
    case System::Surreal:
        return surreal();
    }
    return Theme::defaultDark();
}

} // namespace

Theme systemTheme(System system) {
    Theme theme = designedTheme(system);
    standOnScenery(theme, system);
    return theme;
}

namespace {

// A soft blob of colour: what glass frosts and light falls on. `at` and `radius` are fractions of
// the scenery's width and height. It is a disc of 0.6 of the radius blurred by 0.55 of it, drawn as
// the radial gradient that blur makes, out to 2.25 radii where it has faded. Drawn as a blur it
// changed with its size: a blur's sigma is capped (128 device pixels), so on a large editor or at
// 200 % a blob kept a solid core at full strength, and Glass's grounds stood secondary text at
// 3.8:1 where at 480 dips they stood 7.2:1 (§16).
void blob(Painter& p, const Rect& b, Point at, float radius, Color color) {
    const float reach = 2.25f * radius * std::min(b.width, b.height);
    const Point centre{b.x + at.x * b.width, b.y + at.y * b.height};
    // The blurred disc's strength at each eighth of the reach, as a share of its colour's opacity.
    const auto faded = [&](float share) { return color.withAlpha(color.a * share); };
    const Paint glow = Paint::radial(centre, reach,
                                     {{0.0f, faded(0.4485f)}, {0.125f, faded(0.4075f)}, {0.25f, faded(0.3050f)}, {0.375f, faded(0.1870f)},
                                      {0.5f, faded(0.0932f)}, {0.625f, faded(0.0374f)}, {0.75f, faded(0.0120f)}, {1.0f, faded(0.0f)}});
    const Rect square{centre.x - reach, centre.y - reach, 2.0f * reach, 2.0f * reach};
    const Rect drawn = square.intersection(b);
    if (!drawn.isEmpty()) {
        p.fillRect(drawn, glow);
    }
}

void layer(Painter& p, const Rect& b, PatternKind kind, Color ink, float period, float angle, float weight, std::uint32_t seed = 0) {
    Pattern pattern;
    pattern.kind = kind;
    pattern.other = Color::transparent();
    pattern.origin = b.origin();
    pattern.period = period;
    pattern.angle = angle;
    pattern.weight = weight;
    pattern.seed = seed;
    p.fillRect(b, Paint::patterned(ink, pattern));
}

Paint vertical(const Rect& b, std::initializer_list<GradientStop> stops) {
    return Paint::linear(b.origin(), {b.x, b.bottom()}, stops);
}

/// The scenery, its hand-made shapes drawn into `path`, so that a ground records without allocating
/// once its scratch has grown.
void paintScenery(Painter& p, const Rect& b, System system, Path& path);

} // namespace

void paintScenery(Painter& p, const Rect& b, System system) {
    Path path;
    paintScenery(p, b, system, path);
}

namespace {

void paintScenery(Painter& p, const Rect& b, System system, Path& path) {
    switch (system) {
    case System::Classic:
    case System::Count:
        p.fillRect(b, hex(0x1b1e24));
        break;
    case System::Studio:
        p.fillRect(b, vertical(b, {{0.0f, hex(0xf6f8fb)}, {1.0f, hex(0xe4e8f0)}}));
        break;
    case System::Neon:
        p.fillRect(b, vertical(b, {{0.0f, hex(0x0d0920)}, {1.0f, hex(0x030208)}}));
        layer(p, b, PatternKind::Grid, hex(0xff2fd5, 0.07f), 28.0f, 0.0f, 0.04f);
        blob(p, b, {0.15f, 1.0f}, 0.45f, hex(0xff2fd5, 0.35f));
        blob(p, b, {0.9f, 0.05f}, 0.35f, hex(0x2ff3ff, 0.18f));
        break;
    case System::Phosphor:
        p.fillRect(b, Paint::radial(b.center(), std::max(b.width, b.height) * 0.7f, {{0.0f, hex(0x0d1710)}, {1.0f, hex(0x020403)}}));
        break;
    case System::Ultraviolet:
        p.fillRect(b, Paint::radial(b.center(), std::max(b.width, b.height) * 0.7f, {{0.0f, hex(0x230a4a)}, {1.0f, hex(0x05010c)}}));
        layer(p, b, PatternKind::Noise, hex(0xb537ff, 0.18f), 120.0f, 0.0f, 0.2f, 5);
        break;
    case System::Glass:
        p.fillRect(b, Paint::linear(b.origin(), {b.right(), b.bottom()}, {{0.0f, hex(0x0b1d33)}, {1.0f, hex(0x1d0f38)}}));
        blob(p, b, {0.18f, 0.22f}, 0.55f, hex(0xff4fb0, 0.85f));
        blob(p, b, {0.85f, 0.3f}, 0.5f, hex(0x3fd8ff, 0.85f));
        blob(p, b, {0.55f, 0.9f}, 0.55f, hex(0xffae4a, 0.8f));
        break;
    case System::Holographic:
        p.fillRect(b, Paint::linear(b.origin(), {b.right(), b.bottom()},
                                    {{0.0f, hex(0xdff7ff)}, {0.35f, hex(0xf7e3ff)}, {0.7f, hex(0xfff2d5)}, {1.0f, hex(0xdcfff3)}}));
        blob(p, b, {0.2f, 0.3f}, 0.5f, hex(0x5ce1ff, 0.55f));
        blob(p, b, {0.8f, 0.25f}, 0.45f, hex(0xff8fd8, 0.5f));
        blob(p, b, {0.6f, 0.95f}, 0.5f, hex(0xffe066, 0.5f));
        break;
    case System::Laboratory:
        p.fillRect(b, vertical(b, {{0.0f, hex(0xd9d1b9)}, {1.0f, hex(0xc5bca2)}}));
        layer(p, b, PatternKind::Noise, hex(0x8c826d, 0.12f), 80.0f, 0.0f, 0.1f, 9);
        break;
    case System::Digital:
        p.fillRect(b, hex(0x121315));
        layer(p, b, PatternKind::Grid, hex(0x23262a), 32.0f, 0.0f, 0.03f);
        break;
    case System::Industrial: {
        p.fillRect(b, vertical(b, {{0.0f, hex(0x1b1c1e)}, {1.0f, hex(0x121314)}}));
        const Rect band{b.x, b.y, b.width, 12.0f};
        Pattern hazard;
        hazard.kind = PatternKind::Stripes;
        hazard.other = hex(0x151515);
        hazard.origin = band.origin();
        hazard.period = 16.0f;
        hazard.angle = -kPi * 0.25f;
        hazard.weight = 0.5f;
        p.fillRect(band, Paint::patterned(hex(0xffc21a), hazard));
        p.fillRect({b.x, b.bottom() - 12.0f, b.width, 12.0f}, Paint::patterned(hex(0xffc21a), hazard));
        break;
    }
    case System::Brut: {
        p.fillRect(b, hex(0xefe9dc));
        layer(p, b, PatternKind::Noise, hex(0xb8ab8f, 0.25f), 90.0f, 0.0f, 0.2f, 3);
        layer(p, b, PatternKind::Grain, hex(0x5a5040, 0.12f), 1.0f, 0.0f, 0.5f, 4);
        // Paint put down fast: a red disc and a blue slab behind everything, their edges wandering.
        path.clear();
        detail::sketchCircle(path,{b.x + b.width * 0.82f, b.y + b.height * 0.2f}, std::min(b.width, b.height) * 0.16f, 1.2f, 77u);
        p.fillPath(path, hex(0xd6281f, 0.85f));
        p.save();
        p.translate(b.x + b.width * 0.1f, b.y + b.height * 0.78f);
        p.rotate(-0.12f);
        p.fillRect({0.0f, 0.0f, b.width * 0.34f, b.height * 0.14f}, hex(0x1b4fa0, 0.85f));
        p.restore();
        break;
    }
    case System::Street:
        p.fillRect(b, hex(0x3a3b3d));
        layer(p, b, PatternKind::Noise, hex(0x55565a, 0.8f), 40.0f, 0.0f, 0.4f, 11);
        layer(p, b, PatternKind::Grain, hex(0x1f1f21, 0.35f), 1.0f, 0.0f, 0.5f, 12);
        blob(p, b, {0.12f, 0.18f}, 0.4f, hex(0xff2e88, 0.55f));
        blob(p, b, {0.92f, 0.85f}, 0.35f, hex(0x00e5ff, 0.45f));
        break;
    case System::Psychedelic:
        p.fillRect(b, Paint::linear(b.origin(), {b.right(), b.bottom()}, {{0.0f, hex(0x5a0f6e)}, {0.5f, hex(0x2b1150)}, {1.0f, hex(0x0d4e63)}}));
        layer(p, b, PatternKind::Noise, hex(0xff8a00, 0.35f), 110.0f, 0.4f, 0.55f, 21);
        layer(p, b, PatternKind::Noise, hex(0xff3cac, 0.3f), 70.0f, -0.3f, 0.6f, 22);
        break;
    case System::Organic:
        p.fillRect(b, Paint::radial(b.center(), std::max(b.width, b.height) * 0.7f, {{0.0f, hex(0x154a40)}, {1.0f, hex(0x061210)}}));
        layer(p, b, PatternKind::Cells, hex(0x5dffb4, 0.08f), 44.0f, 0.0f, 0.08f, 31);
        break;
    case System::Luxury:
        p.fillRect(b, vertical(b, {{0.0f, hex(0x141415)}, {1.0f, hex(0x09090a)}}));
        break;
    case System::Toy:
        p.fillRect(b, hex(0x2d6cdf));
        layer(p, b, PatternKind::Dots, hex(0xffffff, 0.12f), 22.0f, kPi * 0.25f, 0.3f);
        break;
    case System::Blueprint:
        p.fillRect(b, hex(0x0f3b7a));
        layer(p, b, PatternKind::Grid, hex(0x7fb0f0, 0.12f), 10.0f, 0.0f, 0.1f);
        layer(p, b, PatternKind::Grid, hex(0x9cc2f0, 0.28f), 50.0f, 0.0f, 0.03f);
        break;
    case System::Surreal:
        p.fillRect(b, vertical(b, {{0.0f, hex(0xf6c7b8)}, {0.55f, hex(0xc9a7d8)}, {1.0f, hex(0x8f8bcf)}}));
        blob(p, b, {0.78f, 0.28f}, 0.3f, hex(0xffe3a3, 0.9f));
        p.fillRect({b.x, b.y + b.height * 0.74f, b.width, 1.0f}, hex(0xffffff, 0.35f));
        break;
    }
}

/// An editor's ground in a visual system (§16): the scenery kScenery names, then the veil.
class SceneryLook final : public Look {
public:
    [[nodiscard]] bool paints(LookPart part) const noexcept override { return part == LookPart::Ground; }
    void paint(Painter& painter, LookPart part, const Rect& box, const LookState& state, const Theme& theme,
               LookScratch& scratch) const override {
        if (part != LookPart::Ground || box.isEmpty() || !std::isfinite(box.width) || !std::isfinite(box.height)) {
            return;
        }
        const std::optional<System> system = systemWithId(theme.name(kScenery));
        if (!system.has_value() || *system == System::Classic) {
            painter.fillRect(box, theme.color(state.tone != 0 ? state.tone : theme::kColorBackground));
            return;
        }
        painter.save();
        painter.clipRect(box);
        paintScenery(painter, box, *system, scratch.paths[0]);
        painter.restore();
        const float amount = theme.metric(kVeilAmount, 0.0f);
        if (std::isfinite(amount) && amount > 0.0f) {
            const Color veil = theme.color(kVeil, theme.color(theme::kColorBackground));
            painter.fillRect(box, veil.withAlpha(std::min(amount, 1.0f)));
        }
    }
};

} // namespace

} // namespace keel::ui::visual

namespace keel::ui::detail {

const Look& sceneryLook() noexcept {
    static const visual::SceneryLook look;
    return look;
}

} // namespace keel::ui::detail
