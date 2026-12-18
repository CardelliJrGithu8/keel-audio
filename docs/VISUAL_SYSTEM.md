# The visual system

Optional generated bitmap materials and reusable artwork looks: [Material artwork](ARTWORK.md).

Keel should not answer the question "what does a Keel plug-in look like?". A brutalist distortion,
a fluorescent bass synthesizer, a luxury mastering processor and a surreal reverb should all be
built on it and look as though they came from different worlds. This document is the architecture
that makes that possible, and the measured state of each part of it. It sits beside two others:

- **docs/UI_DESIGN.md** is the UI stack itself: Painter, display lists, the renderer, text,
  elements, widgets.
- **docs/VISUAL_LANGUAGE.md** is Codex's design-token layer, adopted whole on 2026-09-30: palettes,
  materials, geometry, typography, lighting and motifs, composed into Theme tokens.

What this document adds is the part those two could not reach:

- the render vocabulary a visual system is made of (§2, §3);
- how an element declares what it paints beyond itself (§4);
- looks, which draw a control without owning what it does (§5);
- the parametric look and typography's treatment (§6);
- eighteen complete systems (§7);
- the showcase, and a recipe for a product's own identity (§8);
- readability held by test, and systems generated to it (§9);
- looks for text fields, dropdowns, tabs, menus and the scene's tooltip (§10);
- a person's choice of appearance, kept for them and the product, and high contrast (§11);
- the theme explorer: a theme edited live with controls, and exported (§12);
- colour vision: every figure and every state held for the three dichromacies as well as typical
  eyes, and a dichromat's view drawn on screen (§13);
- looks for the frame a menu opens in, for lists, trees and tables, and for scroll bars (§14);
- Windows' own high contrast followed by a product's appearance, and a meter's range outlined (§15);
- every system as a person's choice in any product, each standing on its scenery under a veil that
  words read on (§16).

## 1. Audit (2026-09-30)

Taken before anything was built, from the code on `work/editors` after Codex's visual-language
commits were adopted. The product findings were read from each product's own branch where it has
not landed.

**Where appearance is decided today.**

- **Colours and metrics.** Theme tokens (`keel/ui/core/theme.hpp`): 22 colours, 7 metrics and 4
  font roles, addressed by hashed names.
  - `defaultDark()` and `defaultLight()` exist. The light theme overrides 18 colours and no
    product uses it.
  - Codex's `visual::Design` compiles 23 semantic inks and a style into the same tokens
    (VISUAL_LANGUAGE.md).
  - A missing colour renders magenta: the fallback in `Theme::color`.
- **Typography.** A `ThemeFont` is a size, a weight and a family name. The only face shipped is
  Inter (variable weight, SIL OFL). Codex added a family registry on the scene, so a product can
  register a face it loads itself. There is no tracking, case or text-effect control.
- **Controls.** Every widget paints itself directly with tokens.
  - `metric.radius`, `metric.border`, `metric.controlHeight` and `metric.focusRing` are read
    widely.
  - `metric.depth` is read by Knob, Toggle and Meter only.
  - Geometry is fixed in code:
    - the Knob's proportions and its 0.75π start and 1.5π sweep;
    - the Slider's 7-px thumb and 6-px track;
    - the Toggle's 36 × 20 switch;
    - the Meter's gaps and radii;
    - the tooltip's radius.
  - `metric.spacing` and `color.accentText` are read by nothing.
- **Backgrounds, borders, shadows, gradients.**
  - A Panel is one rounded fill and one border.
  - "Depth" is drawn with gradients: a bevel ring, a specular spot, and a shadow approximated by
    a radial gradient.
  - There were no textures and no blur.
- **Anything like a skin or look-and-feel.** There was none. Products that wanted another look
  subclassed a widget and replaced its paint:
  - **High Wired Nerves**
    - has 98 colour literals;
    - has two rotary painters of its own: `SeedKnob`, and the rack's dials;
    - draws cables, jacks and a keyboard by hand.
  - **Codex's EARTHQUAKE interface** (`Instrument*` widgets)
    - replaces almost every widget's paint;
    - has 58 colour literals;
    - defines the same five colour constants twice;
    - has its own LED-ring knob.
  - **Spectral Scrambler**
    - `TintedKnob` copies the Knob's arc geometry, with a comment saying so, and depends on the
      order of the Knob's children;
    - `TextLine` re-implements Label with fixed pixel sizes.
  - **Virtual Theremin** has its own `TextLine`.
  - **Bad Memory** has its own progress bar.
- **Runtime switching.**
  - `Scene::setTheme` restyles and repaints everything.
  - Codex's `Element::setThemeOverride` gives a subtree its own theme.
  - There was no way to change how a control is drawn, only the tokens it is drawn with.

**What the renderer could not do.** It could draw solid, linear and radial fills, paths, strokes,
text, images, rectangle clips and opacity layers. It had no blur, no additive light, no
procedural texture and no soft shadow. That is why Codex's Neon composition could not glow: its
halo is a radial gradient that is 35 % opaque at the centre. It is also why Glass had to be a
gradient with no frosting. Every style in the brief that depends on light or depth hit this limit
first:

- neon, glow-in-the-dark and ultraviolet;
- glass and holographic;
- luxury, industrial and laboratory.

**A defect found on the way.** The renderer's layer-texture pool held its textures by value in a
vector. A layer opened inside another layer of a different size could grow the pool while the
outer layer was still being drawn, and that moved the outer layer's texture. On `main` two nested
layers of different sizes, on a fresh renderer, rendered black (measured with a probe against
`main`, 2026-09-30). The pool now holds each texture by pointer
(`gpu_nested_layers_and_effects_keep_their_own_textures`).

## 2. The render vocabulary

Everything a style is made of reduces to a small set of drawing operations. Each one is a Painter
call recorded into the display list, so it works:

- inside any element;
- at any scale;
- in a partial frame;
- in every renderer that draws the list.

It runs only where the UI thread renders. Nothing here is reachable from audio.

| Primitive | API | How it is drawn | Cost |
|---|---|---|---|
| **Emission** (light) | `Paint::emission`, `Paint::withEmission` | The shader scales the premultiplied alpha by `1 - emission`, so the colour adds to what is below instead of covering it | Free: one multiply |
| **Procedural patterns** | `Paint::patterned(first, Pattern)` | Evaluated per pixel in the shader, anti-aliased by a box filter over the pixel's footprint | Arithmetic only; Cells takes nine hashes a pixel |
| **Soft shapes** | `Painter::fillSoftRoundedRect`, `fillSoftCircle`, `SoftShape{sigma, spread, offset, inset}` | A Gaussian-blurred rounded rectangle in closed form. Along the straight edges the blur is the exact product of two differences of the normal distribution. Near a corner each row is exact, and the rows are summed over eight bands weighted by the Gaussian's exact mass | One instance at any size. Pixels more than 3σ inside or outside skip the integral; only the corners take the bands |
| **Soft strokes** | `Painter::fillSoftLine`, `fillSoftArc`, `SoftStroke{width, sigma, cap}` | A blurred straight stroke, or a blurred arc, in closed form. A straight stroke is a rotated rectangle, blurred exactly as a product along and across it. An arc's profile across the stroke is exact; along it, it is exact while σ is small against the radius. A round end carries a round cap's area as a flat extension | One instance; about four evaluations of the distribution per pixel |
| **Layer effects** | `Painter::saveLayer(bounds, opacity, LayerEffect)`: `blur`, `glow`, `shadow`, `pixelate`, `chromatic` | The layer's content renders offscreen, is reduced when the blur is wide, blurred in two separable passes, and composited under the content | A layer texture, up to three pass textures, three to five full-texture passes |
| **Colour vision** | `LayerEffect::colorVision(vision)`, or `Element::setLayerEffect` for a subtree | Each pixel of the layer as someone with a dichromacy sees it, in linear light, from the model's own numbers (§13) | A layer texture; one pass, arithmetic only |
| **Backdrop** (frosted glass) | `Painter::fillBackdrop(shape, Backdrop{sigma, saturation, brightness})` | What is already drawn under the shape is copied out, blurred and re-toned, then drawn back inside the rounded shape | A copy plus the blur passes over the shape grown by 3σ |

The eight patterns are listed below. Each draws `Paint::color` and `Pattern::other` in proportions
set by `weight`, over a lattice defined by `period`, `angle`, `origin` and, for the random kinds,
`seed`.

| Pattern | Draws | Typical use |
|---|---|---|
| Stripes | bands; `weight` is the first colour's share of each period | scanlines, hazard stripes, hatching, ruled paper |
| Grid | lines both ways, `weight × period` wide | graph paper, LED screens, blueprint |
| Dots | discs `weight × period` across | halftone, perforated metal, dot-matrix screens |
| Checker | squares one period on a side | test cards, floors, pixel art |
| Grain | an independent random mix per cell | film grain, paper tooth, sensor noise, dither |
| Noise | smooth fractal value noise; `weight` 0 soft, 1 hard-edged | clouds, marble, smoke, camouflage |
| Cells | walls between random cells, `weight` thick | membranes, scales, foam, cracked glaze |
| Brushed | random fibres along the angle | brushed metal, bristle, wood grain |

The random kinds hash the lattice cell with a fixed 32-bit integer hash. The tests carry a C++ copy
of it and check the grain bit for bit. The same seed therefore gives the same texture on every GPU,
in every frame and at every partial repaint.

**Limits, stated rather than hidden.**

- **Soft shapes and soft strokes.**
  - They take solid and gradient paints. A pattern on one draws as its first colour.
  - Under rotation a soft shape's blur is of its axis-aligned bounds. Soft lines and arcs turn with
    their transform.
- **Round ends of soft strokes.**
  - A blurred half-disc has no closed form, so a round end is drawn as a flat extension with the
    same area: π/4 of the half-width.
  - With the blur at three quarters of the half-width it is within 7/255 of a true round cap
    (`gpu_soft_lines_and_arcs_match_a_brute_force_gaussian`), and closer as the blur widens.
  - A crisp round-ended line is `Painter::strokePath`'s.
- **Backdrops.**
  - They need an axis-aligned transform. Under rotation they draw nothing.
- **Blurs.**
  - Wider than 128 device pixels, a blur is drawn at 128.
  - Recordings clamp σ to 256 of their own units.
- **Layer effects.**
  - They cover whatever the group drew, text included.
  - They are not masks: arbitrary masking is not in this vocabulary yet.

**Where each effect in the brief lives.**

| Effect | Home | State |
|---|---|---|
| Linear, radial and multi-stop gradients | native paint (8 stops) | existed |
| Translucency, clipping (rectangles) | native | existed |
| Emissive controls, light, additive glow | `Paint::emission` | **built** |
| Soft shadows, hard shadows, outer glow on panels, keys, LEDs and caps | soft shapes (hard is σ = 0) | **built** |
| Glowing value arcs and rings, neon tubes, lit segments, cable halos | soft strokes with an emissive paint | **built** |
| Inner glow, inner shadow, inset surfaces, embossing, recessed screens | inset soft shapes | **built** |
| Bloom and glow of arcs, text, paths or anything | `LayerEffect::glow` (transparent tint = own colours) | **built** |
| Drop shadow of any shape, including paper cut-outs and stickers | `LayerEffect::shadow` | **built** |
| Controlled blur | `LayerEffect::blur` | **built** |
| Glass blur, frosting | `fillBackdrop` | **built** |
| Pixelation | `LayerEffect::pixelate` | **built** |
| Chromatic aberration, colour fringes | `LayerEffect::chromatic` | **built** |
| Scanlines, halftone, grids, hatching, hazard stripes | patterns | **built** |
| Noise, grain, procedural textures (clouds, cells, brushed metal) | patterns | **built** |
| Metallic surfaces | brushed pattern + gradient + soft highlight | built from parts |
| Vignette | radial gradient over the panel | existed |
| CRT | scanlines + glow + vignette (no curvature) | built from parts |
| Edge lighting, rim light | gradient strokes, emissive strokes | existed and built |
| Animated gradients, pulsing | the paint's parameters driven by a finite animation (§5) | vocabulary exists; policy not yet |
| A design as a dichromat sees it | `LayerEffect::colorVision` (§13) | **built** |
| Masks beyond rectangles | layer with a mask: future renderer work | **not yet** |
| Distortion, refraction, CRT curvature | a displacement pass: future | **not yet** |
| Painted textures, scratches, collage, spray, torn paper, stickers | product artwork through the scene's `ImageStore`, composited with the effects above | products supply; Keel ships no artwork |

## 3. Offscreen passes, budgets and partial frames

A blur's cost grows with its reach, so the passes reduce the layer before blurring when the blur is
wide. A layer with σ above 8, 16 or 32 device pixels is halved once, twice or three times with 2 × 2
box averages. The blur itself then never needs more than 16 texels of sigma, a kernel of at most 97
taps, taken as at most 49 bilinear samples per pass. Blurred textures are sampled back bilinearly.
Measured against a CPU reference, the reduced glow lands within 3/255 of the full-size one
(`gpu_layer_glow_shadow_and_blur_spread_what_they_should`).

Layer effects sample beyond a layer's edge as transparent: the layer has nothing outside itself.
Backdrops clamp instead, because the scene beneath continues.

**Partial frames.** The window repaints only its damaged rectangle, but a glow paints beyond its
content and a backdrop reads beyond its shape. When the damage touches either, the region grows to
take the whole effect (`FrameBuilder::expandRegion`). Taking one effect whole can bring another
into the region, so the growth repeats until nothing more is touched. Two partial frames, one
touching a glow's halo and one touching a backdrop's reading band, reproduce a whole frame exactly
(`gpu_partial_frames_take_whole_every_effect_they_touch`, worst difference 0/255). A colour-vision
layer reads and paints each pixel alone, so it takes nothing more: a partial frame inside one redraws
its region only and matches a whole frame exactly (§13).

**Textures.** Layer and pass textures come from one pool of 32, reused by size. The pool holds
them by pointer, so a texture in use never moves (§1).

**What it costs.** Measured 2026-09-30 by `keel_ui_gpu_bench --filter effects` (MSVC Release)
on this machine's default adapter, Intel(R) UHD Graphics. The load was 8 % and the SPSC canary read
1.6 ns. The editor has 72 controls at 1280 × 720 dips, drawn at 200 % (2560 × 1440 pixels). The
figures are medians of whole frames, submission through GPU completion:

| Frame | Median |
|---|---|
| The editor without effects | 2.70 ms |
| 72 analytic arc glows (every value arc lit) | 3.90 ms |
| 72 glow layers (the same halos, offscreen) | 12.24 ms |
| 144 soft shadows (a panel and a cap each) | 10.54 ms |
| 4 frosted-glass backdrops | 3.40 ms |
| Full-frame grain and 72 brushed-metal panels | 5.46 ms |
| Everything at once, glows analytic | 15.34 ms |
| Everything at once, glows as layers | 23.82 ms |
| **One glowing knob moving** (the partial frame a live editor pays, grown to take its glow) | **0.48 ms** |

What this says:

- **The choice of glow matters most.** Seventy-two glows cost 1.2 ms over the bare editor
  analytically, and 9.5 ms as layers. A style that lights its controls uses soft strokes and soft
  shapes. Glow layers are for what those cannot describe: text, and arbitrary paths.
- **Soft shadows are the heaviest static element.** They are drawn once and repainted only where
  damage touches them.
- **A shadow drawn only outside its own shape would roughly halve their cost.** This is the
  common case under an opaque panel, but the option is not built.
- **Whole frames are rare in a live editor.** They are paid when the editor opens, resizes or
  changes theme. The 0.48 ms is what an animating control pays.
- **What these figures do not claim.** They are not a claim about any other GPU, or about a
  host's deadline.

## 4. Painting beyond the bounds: ink outset

An element that paints a halo or a soft shadow outside its bounds declares how far with
`Element::setInkOutset(dips)`. Every repaint, move and removal of that element damages its bounds
grown by the outset, so nothing it painted is left on screen after it moves or changes
(`ui_scene_an_element_s_ink_outset_is_repainted_with_it`). Hit testing and layout still use the
bounds alone. An element whose children paint beyond it covers them with its own outset.

## 5. Looks: how a control is drawn, kept apart from what it does

Before looks, a product wanted a different knob had to subclass the widget and replace its paint.
Doing so copied the widget's geometry and depended on the order of its children (§1). A **look**
separates the two:

- The widget keeps everything it does: its value, gestures, keys, semantics and parameter binding.
- The look is handed a `LookState` and paints. That state holds everything that changes the
  picture and nothing that changes the behaviour: value, origin, steps, hover, press, focus, enabled,
  checked, a meter's levels and peaks, a dropdown's open list, a menu's separator, a tab's place in
  its strip, and a stable seed for anything drawn by hand.
- **Where a knob's or slider's seed comes from.** Its `id()` when it has one, and its title otherwise
  (`RangeControl::lookKey`, since 2026-10-03). A product that renames a control gives it an id, so its face
  stays the same under a new name. High Wired Nerves asked for this: its macro knobs take a new name with
  every patch, and the title alone redrew 381 of a knob face's 3,136 pixels under the parametric look.
- A look cannot change behaviour, because it never sees an event.

`ui_looks_change_the_picture_and_never_the_behaviour` puts two knobs, one plain and one in Neon,
through the same drag, wheel and keys. Their values and semantics stay identical throughout.
`ui_looks_leave_fields_dropdowns_tabs_and_menus_working_as_they_were` does the same for a text
field, a dropdown with its menu and a strip of tabs (§10).

**Which look draws a control.** Keel's knob, slider, toggle, button, panel, meter, text field,
dropdown, tab and menu each resolve their look in this order (`resolveLook`); the scene's tooltip
resolves the same way from the scene's theme (§10):

1. the element's own name (`Element::setLook`), for one control drawn differently from its family;
2. its theme's `look.<family>` name (`look.knob`, `look.slider`, ...), for a whole family, and through
   Codex's `Element::setThemeOverride`, for a family within one subtree;
3. its theme's `look.all`.

Each name is looked up first in the scene's own library (`Scene::addLook`, the product's looks) and
then among Keel's. A name nothing answers to, or a look that does not paint that family, falls
through. With no look at all, the widget paints itself exactly as before, including Codex's
painters when its visual tokens are on. That is why every existing editor is unchanged.

**Painting beyond the control.** A look's `reach` becomes the widget's ink outset (§4), so its
glows and shadows are repainted with it. `ui_looks_every_part_draws_geometry_of_its_own_within_its_reach`
checks that what each part records stays inside that reach.

**A product's own look.** It is a class and a name, and nothing else changes:

```cpp
class BrassKnob final : public keel::ui::Look {
public:
    bool paints(LookPart part) const noexcept override { return part == LookPart::Knob; }
    void paint(Painter& p, LookPart, const Rect& face, const LookState& s, const Theme& t, LookScratch& scratch) const override {
        // anything the render vocabulary draws, from s.value, s.origin, s.hovered, ...
    }
    float reach(LookPart, const Rect&, const Theme&) const noexcept override { return 6.0f; } // its glow
};
scene.addLook("myproduct.brass", std::make_shared<BrassKnob>());
theme.setName(look::kKnob, "myproduct.brass");         // every knob
masterKnob.setLook("myproduct.brass");                  // or just this one
```

## 6. The parametric look, and typography

Keel's own look, `keel.parametric`, builds each family from named parts, sized by metrics and
coloured by inks. Every choice is a token, so a look is data:

- it travels in a theme's JSON;
- a subtree can override it;
- a tool can edit it.

Each choice draws geometry of its own, not a recolouring: every one of the 106 choices has a
distinct colour-blind signature (`ui_looks_every_part_draws_geometry_of_its_own_within_its_reach`).

| Part (name token) | Choices (the first is the default) |
|---|---|
| `look.knob.cap` | flat, dome, machined (knurled skirt, spun and brushed top), soft (rubber), glass (frosted), disc (fluorescent), fluted (bakelite), sketch (hand-drawn), polygon (hex nut), none |
| `look.knob.indicator` | line, dot, notch, needle (reaching the scale, with a hub), glow, none |
| `look.knob.scale` | arc, segments (an LED ring), dots, ticks (a printed scale), ring, none |
| `look.slider.track` | line, groove (cut in), rail (a fader slot with a printed scale), segments, fill |
| `look.slider.thumb` | disc, cap (a fader cap), bar, glow, none |
| `look.toggle.shape` | pill, rocker, lever (a bat handle), lamp (a lit key), slide |
| `look.button.shape` | flat, raised, pill, outline, glass, key (a keycap that sinks), sticker (leaning, with a margin), sketch |
| `look.panel.surface` | flat, gradient, glass, brushed, paper, grid, scanlines, noise, cells, dots, hatch |
| `look.panel.edge` | line, double, bevel, glow, rough, none |
| `look.meter.style` | bar, segments, dots |
| `look.field.shape` | box, underline (a rule, lit while typing), inset (cut in), pill, glass, sketch; a dropdown's box too, and a list's |
| `look.dropdown.mark` | chevron, triangle (each points up while the list is open), arrows (up and down) |
| `look.tab.style` | underline (a lit bar), pill, box, folder (the idle tabs set back), segmented (one joined control) |
| `look.menu.highlight` | fill, bar (a lit bar at the row's edge), outline; a list's chosen row too |
| `look.menu.check` | tick, dot, bar |
| `look.tooltip.shape` | box, pill, glass, sketch, card (casting its own shadow) |
| `look.popup.frame` | panel, card (lifted on its own shadow), glass, outline (drawn round in the lit colour), sketch (§14) |
| `look.list.rows` | plain, stripes (every other row a shade toward the text), rules (a hairline under each) |
| `look.list.header` | rule, band (titles on a shade of their own), plain |
| `look.scrollbar.style` | overlay (floating, part transparent), groove (lit in the unlit), glow, rail (solid, across a hairline), sketch |

**Metrics.** All under `metric.look.*`, clamped:

| Metric | Range (default) | What it sets |
|---|---|---|
| `light` | 0..1 (0) | how brightly lit parts glow |
| `glowRadius` | dips (4) | the glow's sigma |
| `shadow`, `shadowRadius`, `shadowOffset` | 0 / 4 / 2 | cast shadows |
| `sheen` | 0..1 (0.5) | specular light |
| `capSize` | 0.3..0.95 (0.72) | a knob cap's size |
| `scaleWidth` | dips (3) | a scale's or track's width |
| `segments` | 3..64 (21) | segments in a scale or ring |
| `roughness` | 0..1 (0.5) | how far hand-drawn lines wander |
| `texture`, `texturePeriod` | 0..1 / dips | a surface pattern's strength and scale |
| `frost` | dips (10) | the glass blur |
| `tilt` | radians | a sticker's lean |

**Inks.** All under `color.look.*`, each falling back to a general token: `cap`, `key`, `pointer`,
`edge`, `lit`, `unlit`, `mark`, `glow`, `pattern`, and for §10's parts `well` (what text is typed
on, and a list's rows sit on; falls back to the track), `highlight` (a menu's highlighted row and
a list's chosen one; falls back to `color.selection`) and `tip` (a tooltip's box; falls back to
the raised surface). For §14's: `popup` (the face of a popup frame that is not a panel; falls back
to the raised surface) and `thumb` (a scroll bar's thumb; the lit colour where it lies in a groove
or glows, the mark's otherwise).

The pointer is drawn in `pointer`, whatever its shape. Without one of its own, a dot or a glowing
line takes `lit`, because they are lights, and a line, a notch or a needle takes `mark`
(`ui_a_knob_s_pointer_takes_its_own_colour_whatever_its_shape`). Until 2026-09-30 a dot and a
glowing line always took `lit` and ignored `pointer`. So Street's lime dot, Psychedelic's dark dots
and the generator's dark dots on coloured caps were drawn in the lit colour. That was a fault in
the look, and it is fixed.

Lit parts glow the way a tube does: a tight bloom hugging the stroke over a wider halo. A thin
line blurred wide is dim, so the halo's body is wider than the stroke. Both are soft strokes: one
instance each, no layer.

**Typography.** A font role (`ThemeFont`) now carries three treatments, and `Label` honours them:

- **`tracking`**: extra space after each letter in ems, between letters and never inside one. A
  letter's glyphs share a cluster and move together.
- **`upper`**: capitals. ASCII letters are capitalised before shaping, so kerning is the capitals'.
  Other scripts are left as written.
- **`glow`**: a bloom in the letters' own colour. It is a layer effect, so it is for titles and
  readouts, not every label.

Theme JSON carries all of it (`ui_theme_json_carries_looks_and_typography`):

```json
{"names": {"look.all": "keel.parametric", "look.knob.cap": "machined"},
 "fonts": {"title": {"size": 18, "weight": 300, "tracking": 0.3, "case": "upper", "glow": 0}}}
```

## 7. Visual systems

`keel/ui/widgets/visual_systems.hpp` holds eighteen complete systems. Each is written the way a
product would write its own:

- nine palette anchors for Codex's `visual::compose`, which derives every other token;
- the parametric look's parts, light, shadow, proportions and inks;
- the typography's treatment.

They are starting points to copy and change, not skins. `systemTheme(System)` gives the theme, and
`paintScenery` gives the backdrop it is shown on, so that glass has something to frost and light has
something to fall on. Each also chooses its fields, dropdown marks, tabs, menu rows and tooltips;
§10 lists them.

| System | Knob | Other parts | Light, surface, type |
|---|---|---|---|
| Classic Dark | Keel's own | Keel's own | unchanged: no look named |
| Bright Studio | white domes, arc | raised buttons, pill switches | soft elevation; bold title, small tracked capitals |
| Neon | no cap, a glowing arc and pointer | outline buttons, segment meters | light 0.9; glowing edge; glowing title |
| Glow in the Dark | matte cap, luminous printed ticks | a rail with a glowing thumb, lamps, dot meters | phosphor light on grain; widely tracked capitals |
| Ultraviolet | fluorescent discs and dots | filled sliders, lamps | light 1.0 on a violet haze |
| Glass | frosted bubbles, a ring | glass buttons, grooves | smoked panes (σ 14) over colour, long soft shadows |
| Holographic | glass, segments | glass buttons | pale iridescent glass; a violet core with a cyan halo |
| Retro Laboratory | fluted bakelite, printed ticks, white pointer | fader caps, bat levers, keycaps | paper panel, double printed frame, tracked capitals |
| Retro Digital | an LED segment ring | segment sliders, lamps, membrane keys | grid panel, LED light |
| Industrial | hex nut, notch, bold ticks | fader caps in grooves, levers | brushed steel, bevels, hazard stripes, heavy capitals |
| Art Brut | painted discs outlined by hand | scrawled buttons, a slide | raw paper, a wandering ink frame; heavy crude type |
| Street | black rubber, a lime dot, a spray-pink arc | stickers, rockers | concrete noise, spray blobs, hard shadows |
| Psychedelic | orange domes with dark dots, a glowing dot scale | pill buttons | swirling noise fields, glowing edges |
| Bio-Organic | soft caps, spores | grooves with glowing thumbs | membrane cells, soft glow |
| Minimal Luxury | machined gunmetal, a gold notch, fine ticks | gold outline buttons | black, hairline edges, light type tracked wide |
| Toy | yellow rubber, a red dot | chunky yellow fills, slides, red pills | primary colours, hard short shadows |
| Blueprint | needles over printed ticks | outline buttons, rails | white line on a blue grid |
| Surreal | floating pearls, short shadows cast down | a leaning sticker, lamps | milky glass over a dusk |

`ui_visual_systems_are_complete_distinct_and_readable` requires that no two systems choose the same
set of parts. Every system with a look meets WCAG AA pair by pair, and every label reads on the
pixels actually rendered under it (§9). Eleven systems did not when they landed, and were changed
to (§9 lists what and why).

## 8. The showcase, and how a product defines its visual identity

**The showcase.** `keel-visual-showcase` (tools/visual_showcase) renders offscreen through the
software backend, and edits live in a window:

| Command | What it does |
|---|---|
| `--out <dir> [--scale 2]` | The same editor in every system: tabs, three knobs (one bipolar), two switches, a button, a slider, a dropdown, a text field and two meters. Two PNGs each: `<nn>-<name>.png`, and `<nn>-<name>-open.png` with the dropdown's menu open and the button's tooltip showing. Also `atlas.png` (all eighteen), `variants.png` (every part choice alone on one ground) and `contrast.md` (§9). |
| `--out <dir> --generate <n> [--seed <s>]` | Generated systems (§9): two cards (closed, and open), a theme file and a written pitch for each, the measured contrasts, and an atlas. A concept whose words do not read on their pixels fails the run. |
| `--out <dir> --high-contrast [--scale 2]` | Every system made high-contrast (§11), the same cards, each held to 7:1 on its pixels. |
| `--explore [<system>] [--theme <file.json>]` | The theme explorer (§12): a theme edited with controls on this card, its readability measured as it changes, and saved as a whole theme, as changes, or as code. |
| `--explore-check <dir>` | The explorer driven through its own controls with no window, every step checked (§12). |
| `--out <dir> --colour-vision [--high-contrast \| --generate <n>]` | Every state the card shows, drawn twice and compared as typical eyes and each dichromacy see it (§13): `colour-vision.md`, and a sheet of each card as each kind of eyes sees it. A state that does not read for some kind of eyes fails the run. |
| `--live <system> [--theme <file.json>]` | One system in a window. Its theme is reloaded from the file whenever the file is saved, so a glow radius can be tried at 8 and at 14 without building anything. The file starts as the system's own tokens; a file that fails to parse keeps the last good theme and says why. |
| `--export <system> <file.json>` | A system's tokens as theme JSON, to start a product's own from. |

ctest runs the first at 100 % and at 200 % (`keel_visual_showcase_renders`,
`keel_visual_showcase_renders_at_200`), the high-contrast systems at 100 %
(`keel_visual_showcase_high_contrast_reads`), the explorer's check
(`keel_visual_showcase_explorer_check`), and the colour-vision check on the systems, on them made
high-contrast and on twenty-four concepts (`keel_visual_showcase_colour_vision`, `..._high_contrast`,
`..._concepts`). A look that asserts or draws nothing fails the build, and so does a system that stops
reading, for any kind of eyes (§9, §11, §13).

**A product's visual identity, step by step.**

1. **Start from the nearest system.** `Theme theme = visual::systemTheme(System::Laboratory);`. Or
   start from a Codex `visual::Design` (palette and style) through `visual::compose`.
2. **Change tokens.** Swap palette anchors, pick parts, set light and shadow, set the type's
   tracking, capitals and glow. The explorer (§12) does it with controls and shows each change at
   once; what it makes goes into the product as code or as a JSON file merged at start-up
   (`Theme::mergeJson`, hot-reloadable through `ThemeReloader`).
3. **Give one control its own look.** Write a `Look` for the control the product is known by, and
   register it (§5).
4. **Draw artwork** on the scenery: a logo, collage, stickers, paint. Use images in the scene's
   `ImageStore`, composited with the vocabulary of §2.
5. **Offer a choice of appearance, if the product wants to.** Offer whole themes (Dark, Light, High
   contrast, the product's own) through the editor's `appearance()`, and put an `AppearancePicker`
   where people will find it (§11). Keel keeps the choice for the person and the product, never in a
   preset or the plug-in state, and puts it on before the editor is sized. To offer every visual
   system, each standing on its scenery, offer `visualSystemChoices` and mark the root panel as the
   ground (§16). A product whose art
   direction is fixed simply offers no choice. A product that lets users change colours passes the
   result through `visual::readable` before applying it, so no edit can hide a control's state from
   anyone (§9, §13).

**Not built yet.** Each item needs its own increment:

- Looks for the remaining widgets: the popup a menu opens in (its frame is still the popup's own
  painting), sheets, list, table and tree views, and scroll bars.
- New widget families: XY pads, envelopes, sequencers, keyboards, patch cables and sockets,
  oscilloscope, spectrum and waveform frames. Today products draw these themselves with the
  vocabulary.
- Animation policies: pulses, a breathing glow, animated gradients.
- A mark's own contrast measured on its pixels: a pointer, an arc or a meter against what it is
  drawn on. §13 measures what changes between two states, and §9 the words, but not that.
- Masks beyond rectangles; distortion.
- Procedural display faces: seven-segment, dot-matrix, stencil.

## 9. Readability held by test, and generated systems

A style may do anything except hide what a control is doing. This section is how Keel holds that
for its own systems and for the systems it generates.

### What must stand apart

`visual::lookContrast(theme)` measures every pair the parametric look draws where one colour must be
seen against another. It reads the theme through the same token resolution the look paints with
(`readTokens`), and composites each colour as it is drawn:
- the panel over the background, glass at the 55 % it lays down;
- a glass cap at its opacity over the panel;
- a disc cap as its translucent body lit from within.

| Pair | What it guards |
|---|---|
| `text`, `muted` | label and secondary text on the panel |
| `lit` | the lit colour on the panel: value arcs, fills, a switch that is on |
| `value` | the lit part of a scale, track or switch against its unlit part |
| `indicator` | the knob's pointer against what it is drawn on (a knob with no pointer is judged by its scale) |
| `button` | a button's label on its face |
| `meter` | the worst of a meter's colours against its unlit cells |
| `showsValue` | the knob shows its value at all: a pointer, or a scale lit up to it |
| `field`, `placeholder` | typed text and a field's placeholder on its well (a field or a dropdown; an underline field's well is the panel, a glass one's is frosted) |
| `tab`, `tabIdle` | the selected tab's title on its face, and an idle title on what an idle tab sits on (the panel, a set-back folder, a segment's well) |
| `highlight` | a menu's highlighted row and a list's chosen one: its text on the highlight as that style lays it down, on every ground it is drawn on (§14) |
| `tooltip` | a tooltip's text on its box |
| `tabShows` | how different the selected tab looks from an idle one where the look marks it: its face, its lit bar, its outline (§13) |
| `highlightShows` | how different a highlighted or chosen row looks from the rows around it: its fill, its lit bar or outline (§13, §14) |
| `popup`, `popupMuted` | a menu's words, and its secondary words, on the face of the popup it opens in (§14) |
| `row`, `rowMuted` | a list's text on its well and its stripes, and its secondary text there and on its titles' band (§14) |
| `scrollbar` | a scroll bar's thumb against what it lies on: the panel, a list's or a text area's well, a menu's popup, or its groove (§14) |

The figures are WCAG 2 contrast ratios, each as the eyes that see it closest see it: typical eyes or
one of the three dichromacies (§13). `tabShows` and `highlightShows` are CIEDE2000 colour
differences, not ratios.
`ReadabilityRule` sets the figures a theme must reach. `meets()` applies it, and fails a theme on any
single pair a hair short (`ui_readability_rule_holds_every_pair_to_its_figure`).

**Words on a panel are taken at its lightest and its darkest.** A shaded or textured panel is not one
colour: brushed metal runs 8 % lighter and darker across its diagonal and lays light and dark strokes
over that; paper mottles and grains; a grid, dots, cells, hatching and scanlines draw their ink; noise
lifts. Nine tenths of the pixels under a word must read (below), so every pair whose words sit on the
panel, or on a face the panel shows through, is taken against both ends of what the panel is painted
(`panelRange`): text, secondary text, a button's label, a field's text and placeholder, the tabs, the
tooltip. The ends come from the same numbers the look paints with (`detail::panel` in
parametric_look.hpp), so the model and the picture cannot drift apart. Graphics, and a menu's rows on
its own surface, stay on the panel's colour. Before this, a generated system's secondary text stood
at 4.7:1 on brushed metal's flat colour and read 4.3:1 on the pixels.

**Glass is read over scenery.** A pane frosts whatever is behind it, which a theme cannot know, so it
is read over its background moved as far as a fifth toward white or toward black
(`panel::kGlassScenery`). The frost is taken as the renderer does it: away from its luma by the
saturation, brightened, and within the 3/255 the blur is held to. And a pane casts its own shadow on
what it frosts: under its middle the frost reads that too. A generated pale pane over the showcase's
own shadow and scenery read 3.8:1 before either was in the model.

`ui_a_textured_panel_s_range_holds_every_pixel_it_paints` holds the model to the picture. It renders
every surface, pale and deep, at a strong texture, glass over scenery at both edges of its allowance
with a shadow under it, and reads back every pixel: none may lie outside the model's two ends, and
the pixels must reach at least halfway across them, so the model is sound and not uselessly wide.
Brushed and grid ends are the loosest, since their strokes seldom reach full strength.
- The default is the generator's rule: 7:1 for text, WCAG's AAA figure; 4.5:1 for secondary text and
  for the words on a control (a button, a field, a tab, a menu row, a tooltip), an idle tab and a
  placeholder counting as secondary text; and 3:1, WCAG's figure for graphics a user needs to see a
  state, for everything that shows a value.
- `kWcagAA` asks 4.5:1 of all text and 3:1 of graphics. Every one of the eighteen systems meets it,
  for every kind of eyes (`ui_visual_systems_meet_wcag_aa`). The closest to it: Industrial's and Toy's
  secondary text at 4.5:1, and at 3.1:1 Retro Digital's lit colour, Surreal's lit part on its unlit,
  and Bright Studio's meter.
- Both state marks are held a difference of 10 apart, plainly another colour (`ReadabilityRule::shows`).

Luminance contrast is also what keeps a state visible without hue. A pair held to 3:1 still reads for
someone who cannot tell its two hues apart. That is why the rule asks it of every state, and why
Toy's red fills on blue were changed (below). Simulated, the claim held only in part: a protanope sees
red with little of its light, and pairs held at 3:1 for typical eyes fell as low as 2.4:1 for them.
Every figure is now taken for every kind of eyes (§13).

### Measured on the pixels

Nominal figures cannot see what lies under the text: glass lets scenery through, patterns cross the
letters, and knobs cast shadows. Surreal measured 10.3:1 nominally, and its value readouts stood at
1.4:1 on the pixels actually under them. So the showcase measures the text as rendered, every run of
it, whoever draws it: labels, a field's text and placeholder, a dropdown's choice, a menu's rows, the
tooltip.
1. It renders each card twice from one display list: once whole, and once with
   `gpu::RenderParams::text` off, which draws every command but the glyph runs. The second is exactly
   what the text is drawn on, pixel for pixel (`gpu_a_frame_without_text_is_the_ground_the_text_sits_on`).
2. For each glyph run in the list, it takes each glyph's body - from its origin on the baseline, half
   its size across and seven tenths of it up, clipped as the run is - and compares the run's colour,
   composited as drawn, with every pixel of the ground under it.
3. Nine tenths of those pixels must stand 4.5:1 from the text.

A glyph at least half covered by something drawn after it - an opaque or tinted fill, a frosted
backdrop, an image - is out of sight and not measured: the open menu over the card's own controls,
the tooltip over whatever it floats on. The cover is found in the display list, not guessed from the
pixels. A first version counted any glyph whose ground changed, and it measured the card's labels
through Surreal's frosted popup as if they were on show.

ctest runs this at 100 % and at 200 %, with each card closed and again with its dropdown's menu open
and the Reset button's tooltip showing. A system that fails fails the build, and so does a card on
which fewer runs were measured than it draws (17 closed; 21 open, counting those out of sight), so
nothing passes by not being looked at. The lowest run is 4.6:1 at both scales: Glow in the Dark's
placeholder, and Bio-Organic's menu rows.

Generated concepts are measured the same way, closed and open, and held to the same: a concept whose
words do not read fails the run (`keel_visual_showcase_generated_concepts_read`, twenty-four from seed
1). Their scenery is the showcase's own, and it keeps within what glass is read over: a twelfth deeper
at its foot, where it was a quarter, and pools of its accents whose blurred centres reach about a
third of their 35 %.

### What the checks found, and what changed

The first measurement failed eleven of the seventeen systems that name a look, nominally, and seven on
their rendered text. One cause was a fault in the look itself (§6: a dot ignored `look.pointer`). The
rest were colours, and each was fixed by hand with its system's character kept. A figure without a
unit is a contrast ratio. The last column is what each measured when this landed (`8504a7f5`); §10
changed some colours again, and `contrast.md` has today's.

| System | What fell short | What changed | After, at `8504a7f5` |
|---|---|---|---|
| Bright Studio | meter peak on the pale track, 2.6 | a deeper red | 3.6 |
| Glass | meter peak 1.9; secondary text 3.9 on clear glass over cyan, as rendered | a pale-red peak; smoked panes (navy at 50 %) | meter 4.8, text as rendered 7.1 |
| Holographic | meters 1.6; secondary text 3.9 as rendered | deep teal, plum and red inks; darker secondary text | 3.5; 5.5 |
| Retro Laboratory | lit on track 2.7; the amber meter 1.8 | a paler track; ochre ink | 3.2; 3.8 |
| Industrial | secondary text 3.8 on brushed steel as rendered | lighter secondary text | 5.4 |
| Art Brut | meter peak 2.5 | the system's own red | 3.3 |
| Street | the pink arc 2.5; sticker labels 3.5; secondary text 4.4 as rendered | a lighter pink arc, deeper pink stickers, lighter secondary text | 3.4; 6.2; 5.4 |
| Psychedelic | pointer 1.3; button labels 3.0 | the pointer fault fixed (its dark dots show); deeper pink pills | 7.9; 5.3 |
| Bio-Organic | 3.9 where the membrane's walls cross the type | darker walls, lighter secondary text | 5.7 |
| Minimal Luxury | the notch just under 3 on light steel | gunmetal caps with a bright gold notch | 5.0 |
| Toy | lit 1.9, pointer 2.3, buttons 3.3, meters 1.7: red on blue is all hue and no light | yellow fills; the red dot on the yellow cap through `look.pointer`; deeper red pills; mint, yellow and pale-red meters | 4.4, 4.5, 5.6, 3.4 |
| Blueprint | meter peak 2.3; 3.0 where grid lines cross the type | a pale-red peak; lighter secondary text, a grid that stays behind the lettering | 3.8; 4.7 |
| Surreal | lit on track 2.6; meters 1.4; text 1.4 as rendered | a deeper violet; deep inks; milky glass over a lighter dusk, and shorter violet shadows that stop above the values | 4.0; 4.1; 5.0 |

The showcase's `contrast.md` holds every figure for every system. Where a system falls short, it
also lists what `readable()` would move.

### readable()

`visual::readable(theme, rule)` moves only the colours that fall short, for any kind of eyes, each
toward white or black and no further than it must. A theme that already meets the rule comes back
exactly as it was (`ui_readable_moves_what_falls_short_and_nothing_else`). It works in this order:
1. **The panel**, only if it leaves the text no room at its lightest or its darkest: a mid-grey panel
   cannot hold 7:1 in white or in black, so it pales or deepens first, on the side away from the text.
   A glass pane already at its darkest or palest moves the ground behind it as well, since it lets
   that through. Without that, eight seeds in a thousand left their text short of 7:1 on glass.
2. **Text, secondary text and the lit colour** on the panel.
3. **The unlit track.** It moves toward the panel's side, but only while it still shows against the
   panel at 1.2:1, or the knob's range would vanish. If that is not far enough, the lit colour moves
   away from the panel instead, which only raises its contrast there.
4. **The pointer on its cap.** A cap can leave its pointer no room for every eye at once - a red cap is
   light to typical eyes and dark to a protanope's - and then the cap moves away from the pointer's
   side, and the pointer follows if it must (§13).
5. **The key**, which is a button's face, a selected tab's and a set-back folder tab's: it moves until
   the words on each read, each to its own figure, and until a pill, a box, a folder or a segment
   looks plainly unlike what idle tabs sit on. Where the words hold the key too near the panel - a
   white key on a pale one - **the edge** moves instead, and marks the tab.
6. **The well**, which holds a field's text and placeholder and is a segmented strip's idle face.
7. **Secondary text again**, against everything it sits on at once: the panel, a field's well, an
   idle tab. A face already as far as it can go - a white key shaded for an idle folder tab - leaves
   the text to move instead. Without this step, ten seeds in a thousand leave an idle tab short of
   its figure, as low as 4.3:1.
8. **A menu's highlight and a tooltip's box** under the text, and **a meter's colours** on their cells.
   The highlight also looks plainly unlike the rows around it; a tint too faint to do both at its
   opacity is laid on fully.

A walk toward white or black that never reaches its figure lands on the pole itself, so that asking
again changes nothing (§13).

It is for themes a user edits and themes a generator makes. A designed system is better fixed by its
designer: the tests print the figures, and the showcase names the colours.

### Generated systems

`visual::generateSystem(seed)` makes a design exploration, not a random jumble:
- **A family.** One of six material families: luminous polymer, machined metal, printed card and
  bakelite, soft rubber, frosted glass, paint by hand. Each lists the parts it draws from, how it is
  lit, and how it sets type.
- **A borrowed part.** One draw in four, a cap is borrowed from another family: a surprise, never a jumble.
- **A mood.** Dark, pale or saturated. Light goes only with dark grounds; luminous families are
  always dark.
- **A colour scheme** around a base hue: complementary, triadic, analogous or split complementary.
- **Readability first.** The panel is deepened or paled until it leaves room for 7:1 text. A
  saturated yellow at the lightness that suits a blue cannot hold white text at 7:1, and before this
  rule one generated amber panel did not. Then text, secondary text and the accent are placed on it,
  the accent at 4.5:1 so that a track fits between. Then everything else goes through `readable()`,
  holding every word a tenth past the rule: a colour that meets 4.5:1 exactly lands on 8-bit steps
  when drawn, and without the tenth three concepts in a hundred rendered a placeholder at 4.45 to 4.49.
  What marks a state is held a unit past its difference of 10, for the same reason (§13).
- **A pitch.** A name, and a line each for palette, material, knobs, faders, switches and buttons,
  meters, the tabs, fields and menus together, panel and type. Every part's words come from a table
  the compiler checks is complete, so no choice is left without them.

Measured over a thousand seeds (`ui_generated_systems_repeat_meet_the_rule_and_vary`):
- **Every concept meets the rule, for every kind of eyes** (§13), with its panel's texture, its glass's
  scenery and shadow counted. The worst of each pair: text 7.1, secondary text 4.6, lit 4.5, lit on
  track 3.0, pointer 3.0, button labels 4.6 (in every state a button shows them, §11), meters 3.0, field
  text 5.7, placeholder 4.6, selected tab 4.6, idle tab 4.6, menu highlight 4.6, tooltip 4.6; the
  selected tab and the highlighted row both 11.0 apart from what they stand on.
- **Variety.** 450 names and 874 combinations of parts in a thousand seeds; all six materials and all
  three grounds turn up.
- **Repeatable.** The same seed gives the same name, pitch and tokens.

Choices are integer draws. The colours are float arithmetic, and a different compiler could round
one differently; that has not been compared.

**As rendered.** Every word of every generated concept reads on its pixels: a hundred from seed 1
(`--generate 100`, 2026-09-30), closed and open, the lowest run 4.6:1; ctest holds twenty-four of
them. Since §13 each pixel is read as the eyes that see it closest see it, and the lowest is still
4.6:1 (2026-10-01). Getting there found four faults in the model, each now fixed and each caught by a
test when put back:

| Concept (seed) | As rendered | Cause | Fixed by |
|---|---|---|---|
| Brushed Instrument (1) | secondary text 4.3 | brushing's dark strokes, with the model on the flat colour | the panel's lightest and darkest (above) |
| Misty Aurora (67) | secondary text 3.8 | a pale pane over the showcase's scenery, a quarter deeper at its foot | glass read over scenery within a fifth; the scenery kept to it |
| Purple Prism (83) | secondary text 4.4 | the pane frosting its own shadow | the shadow in the model under the pane |
| Crystal Pavilion (289) | text 6.9 nominally, once glass was modelled truly | a black pane over a bright ground cannot hold white text | glass moves its ground too (`readable()`, step 1) |

The same model moved one designed system: Holographic's secondary text deepened from #464b70 to
#3f4468, from 4.2 to 4.7:1 nominally, since its pane frosts its own long shadow. As rendered on its
own scenery it had read 5.4.

`keel-visual-showcase --generate` renders them and writes each theme as JSON. Any one can be opened
with `--live --theme <file>` and changed while a window follows.

### Theme JSON

`visual::themeJson(theme)` writes every token Keel knows by name, the framework's, Codex's visual
tokens and the looks', as JSON that `Theme::mergeJson` reads back. For all eighteen systems and a
generated one, the file read into an empty theme gives back exactly as many tokens, and written again
it is the same file (`ui_theme_json_carries_every_token_back`).

### NOT VERIFIED, and not built

- **Colour vision** is §13's: simulated since 2026-10-01, with its own limits.
- **Only text, and the change between two states, are measured on the pixels.** A pointer's, an arc's
  and a meter's own contrast against what they stand on is nominal, on the panel's flat colour: a
  texture's strokes and a glass pane's scenery are counted for words only. The sheen bands on a
  machined cap and a glow's halo are not in their figures.
- **Only the showcase's editor is checked.** A product's own layout and artwork are the product's to
  measure; the showcase's `textOnGround` is how. So is scenery behind glass that strays further than
  a fifth of the way to white or black from the background.
- **The texture model's fault injection** (2026-09-30) put back each of the four faults the concepts
  found, and removed the generator's tenth for rendering. Each was caught: the model on the flat
  colour (every textured surface outside it, and Brushed Instrument failing the concept run); glass
  over its background alone (outside the model, both tones); the pane's own shadow left out (pale glass
  outside it); glass never moving its ground (eight seeds short of 7:1); no tenth for rendering (the
  concept run failing on a placeholder at 4.49).
- **The fault injection** (2026-09-30, on this section as it landed at `8504a7f5`) applied eleven
  faults, one at a time. Each was caught by the check meant for it: the pointer measured on the panel
  instead of its cap; meters or pointers never moved; the dot drawn in the lit colour; a pointer
  defaulting to the mark; `look.unlit` left out of the JSON; a line box not centred; `meets()`
  ignoring the meters; Surreal on clear glass again; every rendered sample discarded; labels left in
  the ground render. The rendered check has since been rebuilt on glyph runs (above); §10 lists the
  faults applied to it.

## 10. Fields, dropdowns, tabs, menus and tooltips

With §5 to §9, the controls a product is known by could take any look. The widgets around them
could not: the field a preset is named in, the dropdown and the menu it opens, the tab strip, the
tooltip. They drew themselves the same way in every system, so a Neon editor had Keel's grey text
box. They now take looks too.

**What each hands its look.** Each keeps drawing its own text, caret, selection and scrolling. The
look paints what the text sits on and what marks it.

| Widget | Part | Box | State |
|---|---|---|---|
| `TextField`, `TextArea`, a `PathField`'s text box | `Field` | its bounds; a path field's text box | hovered, focused (a path field: a file held over it), enabled |
| `Dropdown` | `Dropdown` | its box, below its title | hovered, pressed, open, focused, enabled |
| `Tabs`, each title | `Tab` | the title's button | checked (the selected tab), hovered, focused, enabled, its index and the strip's count |
| `Menu`, each row (a dropdown's list, a context menu) | `MenuItem` | the row | hovered (the highlighted row), checked, separator, enabled |
| the scene's tooltip | `Tooltip` | the tooltip's box, in the scene's coordinates | a seed from its text |

A dropdown's box is drawn by the field shape, so it matches the fields beside it. The dropdown keeps
its text out of the last 32 dips of the box, and the mark goes there, in a square at the box's right
end that grows with the box up to 46 dips and no further. A mark that kept growing reached 22 dips
into the words of an 80-dip box
(`ui_a_dropdown_s_mark_keeps_out_of_its_text_however_tall_the_box`). The six parts and their choices
are in §6's table.

**The tooltip is the scene's.** Core draws it, and core cannot know the widgets module, where Keel's
looks live. So core keeps a small table of built-in looks (`look::registerBuiltin`, `look::builtin`).
The widgets module fills it the first time any of its widgets resolves a look. `look::resolve(theme,
library, part)` then finds the tooltip's look in the order a widget finds its own: `look.tooltip`,
then `look.all`, each in the scene's library and then among the built-ins. What the look paints
beyond the box is damaged with it when the tooltip shows and again when it hides. Its seed comes from
the text, so a box drawn by hand holds still from frame to frame.

- `ui_look_builtins_come_after_the_scene_s_own_and_a_part_s_name_before_all` holds the order.
- `ui_look_draws_the_scene_s_tooltip_under_its_text_and_is_repainted_as_far_as_it_reaches` holds the
  box, the damage on show and hide, the text above the look, the steady seed, and the plain box when
  the theme names none.
- A scene none of whose elements is a Keel widget that asks for a look - only a product's own
  elements and labels - draws the plain tooltip, because nothing has filled the table. It is known,
  not fixed.

**Behaviour stays the widget's.** `ui_looks_leave_fields_dropdowns_tabs_and_menus_working_as_they_were`
builds a field, a dropdown and a strip of tabs twice: once in Neon, and once in Neon with the look
taken out, so type and metrics match. The same steps go to both, one at a time:
1. a click in the field's text, typing, Home and a Shift selection, typing over it, End and Backspace;
2. the wheel and keys on the dropdown;
3. its menu opened by a press, its highlight moved by a key, painted, and a row chosen by a click;
4. a click on a tab, and the arrows along the strip.

After every step the text, caret, anchor, choice, open state and selected tab agree. At the end so
do the sizes, and the semantics node for node. Both menus opened at the same size on the same row,
and only the looked one was drawn by the look.

**What readability measures.** §9's pairs gained six (§9's table). Each models the face its part lays
under the words: a field's well, a selected tab's key, an idle folder tab's key set back a tenth
toward black, a segment's well, a highlight at the strength its style lays it down, a tooltip's tip.
`ui_look_contrast_measures_each_part_on_the_ink_it_is_drawn_on` gives each ink the words' own colour
and expects the pair to fall to 1:1, so a model reading the wrong ink fails. Without it, a tooltip
modelled on the panel passed every other test and the showcase, because in those systems tip and
panel read alike.

**Reach.** `ui_looks_every_part_draws_geometry_of_its_own_within_its_reach` covers all 90 choices,
each in its fullest state: a checked and highlighted menu row, a selected tab, a shown tooltip, a
field with the focus. A focused field is new: an underline field lights its rule only while typing,
and that light is the widest thing it draws.

**What the systems chose.**

| System | Field | Mark | Tabs | Menu highlight | Check | Tooltip |
|---|---|---|---|---|---|---|
| Bright Studio | box | chevron | underline | fill | tick | card |
| Neon | underline | triangle | underline | bar | dot | box |
| Glow in the Dark | inset | triangle | box | bar | dot | box |
| Ultraviolet | pill | chevron | pill | fill | dot | pill |
| Glass | glass | chevron | pill | fill | tick | glass |
| Holographic | glass | arrows | segmented | bar (fill until §13) | tick | glass |
| Retro Laboratory | inset | triangle | folder | outline | tick | card |
| Retro Digital | box | arrows | segmented | bar | bar | box |
| Industrial | inset | triangle | box | bar | bar | box |
| Art Brut | sketch | chevron | underline | outline | tick | sketch |
| Street | box | triangle | pill | fill | dot | card |
| Psychedelic | pill | chevron | pill | fill | dot | pill |
| Bio-Organic | pill | chevron | pill | fill | dot | pill |
| Minimal Luxury | underline | chevron | underline | outline | tick | box |
| Toy | pill | triangle | segmented | fill | dot | pill |
| Blueprint | underline | arrows | box | outline | tick | box |
| Surreal | glass | chevron | underline (pill until §13) | bar (fill until §13) | dot | card |

Classic Dark names no look, and its widgets draw themselves as before. The generator draws these
parts from each material family's own lists, and a concept's pitch names them. §13 changed three
choices, each where a tint on glass showed a state by a hue some eyes cannot see.

**What the checks found.** The showcase's card now has tabs, a dropdown and a text field, and a
second picture of it with the dropdown's menu open and the Reset button's tooltip showing, under the
pointer that hovers it. Every run of text in both is measured (§9). The first run of the new check
found these, each printed by the build at the time:

| System | What fell short | What changed | Today (`contrast.md`, 100 %) |
|---|---|---|---|
| Glow in the Dark, Blueprint | the hovered outline button's label, 3.6 and 4.2 as rendered: the look's glow outside the edge lit the face behind the words | the outline button's light moved inside its edge, with a faint fill: 18 % pressed, 8 % hovered, 4 % at rest | no longer each card's worst run (4.6 and 5.3) |
| Psychedelic | the hovered pill's label, 4.49 as rendered | a deeper pink key | 5.0 or more as rendered: the card's worst run is the Reset button's, at 5.0 |
| Glass | the selected tab's title on the clear key, 3.46 as rendered | a smoked navy key, at 45 % | tab 16.3; no longer the worst run (4.9) |
| Retro Laboratory | idle folder tabs, 4.0 as rendered; nothing nominal measured them | the idle-tab pair; the folder's idle shade fixed at 10 % toward black; darker secondary text | idle tab 5.1 |
| Bright Studio | the placeholder, 4.0 | a paler well | 5.5 |
| Retro Laboratory | the tooltip's text on its box, 1.1 | a paper tip, and a paper well | 14.5 |
| Retro Digital | the placeholder, 4.2 | a darker well | 5.6 |
| Psychedelic | the tooltip, 2.2 | a deep violet tip | 12.5 |
| Toy | field text, placeholder and tooltip, each short on the colours they fell back to | a deep blue well and tip | 8.2, 6.6, 10.0 |

The lowest run of text in any system, closed or open, is now 4.6:1 (§9).

**Fault injection** (2026-09-30). Twelve faults, one at a time, each built and run and then put back
byte for byte. Each was caught by the check meant for it:

| Fault | Caught by |
|---|---|
| the scene ignores the tooltip's look | the core tooltip test; the reach test (four tooltip shapes drew alike) |
| the tooltip's damage leaves out the look's reach | the core tooltip test, on show and on hide |
| `resolve` reads `look.all` in place of the part's name | both core look tests |
| the renderer ignores `RenderParams::text` | the GPU test; the showcase (648 runs measured against their own text) |
| a looked field moves its caret when painted | the behaviour test, at the step with the paint |
| an active underline field glows past its reach | the reach test, only because it now draws the field focused |
| folder tabs drawn as box tabs | the reach test ("folder draws what another choice draws") |
| a dropdown's mark grows with any box | the mark test: 20 to 22 dips into the words of an 80-dip box |
| the showcase measures text out of sight | the showcase: six runs under the open menus of five systems, 1.1 to 3.4 |
| the model puts a tooltip's words on the panel | at first nothing; then the new model test, all four tooltip shapes |
| `meets()` ignores the idle tab | the rule test |
| `readable()` skips its last secondary-text step | the generator test: ten seeds, idle tabs from 4.3 to just under 4.5 |

**NOT VERIFIED, and not built.**

- The popup a menu opens in was drawn as any panel is, by the panel's look. §14 gives it a look of
  its own.
- The focus ring is each widget's own, as it was; no look draws one.
- A disabled menu row and a menu row's detail text are drawn but were not measured: the showcase's
  menu has neither.
- **In a real window** (the showcase's `--live`, captured with PrintWindow at 300 %), Neon, Retro
  Laboratory and Art Brut drew their fields, dropdowns, open menus and tabs as the offscreen renders
  do. A click, typing and a dropdown's menu worked. Hover, and so the tooltip, could not be seen
  there. A mouse move posted to the window is undone at once by the window's own leave tracking
  (`TrackMouseEvent`) while the real cursor is elsewhere, and the session was locked, so a hover never
  held. The offscreen renders draw the tooltip through the same scene code.

## 11. A person's choice of appearance, and high contrast

A product can let the people who use it choose how it looks: dark or light, high contrast, a night
appearance of its own. Each choice is a whole theme, never a set of loose overrides. The choice
belongs to the person, not the project: Keel keeps it for them and the product, and every editor of
the product they open shows it.

**What a product offers.** `Appearance` (keel/ui/bind/appearance.hpp) holds the choices, each an id,
a name and a theme, and puts one on the editor's scene. Every `Editor` has one, `appearance()`. A
product offers its choices at the top of `build()`, its default first. The poly synth example:

```cpp
appearance().offer({{"dark", "Dark", Theme::defaultDark()},
                    {"light", "Light", Theme::defaultLight()},
                    {"high-contrast", "High contrast", visual::highContrast(Theme::defaultDark())}});
```

- The default goes on at once, so what `build()` then makes is made in it.
- `choose(index)` or `choose(id)` puts a choice on the scene and tells the appearance's observers. An
  id that is not offered changes nothing.
- Offered again, a list keeps the person's choice wherever it has moved to.
- A product that offers nothing, or one theme, looks as it always did.

**The picker.** `AppearancePicker` is a dropdown of the choices. It makes a choice and shows one made
anywhere else, and it hides itself while there are fewer than two. Without a title, in a crowded
header say, a screen reader still names it "Appearance". The poly synth has one in its header, before
Bypass.

**Where the choice is kept.** In `Interface.json`, beside the product's presets folder:
`<user data>/<vendor>/<product>/Interface.json`, under `%APPDATA%` on Windows
(`interfacePreferencesFileFor`). The file is a JSON object, and the choice is its `appearance` key.
- Whatever else the file holds is kept as it was.
- A missing file, a foreign one, or one that is not JSON means the product's default, and it is not
  written over until the person chooses.
- The choice is never in a preset or in the plug-in's state. A project opened on another machine
  opens in that person's appearance.

**Who remembers.** Only what opens an editor for a person reads the file: the CLAP GUI, the VST3 view,
the standalone shell and `keel-ui-demo`'s window. Each calls `Editor::rememberAppearance()` right
after the editor is built and before it asks the editor its size, since another appearance can want
another size. Tests and offscreen renders never call it, so they never read or write a person's
choice. `keel-ui-demo --poly --appearance <id>` opens or renders the synth in one of its three.

**Open editors follow one another.** A choice made in one editor goes at once to every other open
editor of the same product in the process, and to no other product. The editor where it was made
writes the file.

### High contrast

`visual::highContrast(theme)` makes a theme for someone who needs more contrast than it gives. It is
still the same theme: its hues, its look's shapes and its layout stay.
- **The rule.** `kHighContrast` asks 7:1, WCAG's AAA figure, of every word, secondary text included,
  and 4.5:1 of everything that shows a state. Every word is held a tenth past it, as a generated
  system's are, so that it still reads once drawn to 8 bits.
- **What cannot be read flat goes.** A textured or glass panel becomes plain. Glass fields, buttons,
  tooltips and caps become opaque ones. Glows, sheen, cast shadows and the depth Keel's own widgets
  can be drawn with go out. Grounds, outlines and the focus ring are made opaque.
- **The text goes to white or black**, whichever side it was on.
- **Secondary text lies between**: at 7:1 from every ground it sits on, and 2:1 from the text
  (`kHighContrastApart`). Secondary text is also what a disabled control's words and a field's
  placeholder are drawn in, and neither may pass for the real thing. Keel's own dark theme keeps the
  two 2.1:1 apart. The grounds deepen, or pale, until there is room for both.
- **Keel's own widgets as well as the look.** The pairs Keel's widgets draw when no look draws them
  are held too, in the tokens those widgets read:
  - words on the window, a panel, a raised face and a field's fill, at rest and under the hover and
    pressed overlays;
  - the accent on each ground at 4.5:1, outlines at 3:1 and the focus ring at 4.5:1;
  - the meters on their track, and words on a selection.

  The look's pairs go through `readable()` at the rule. Either step can move a colour the other
  reads, so the two take turns until neither moves anything. Held for every kind of eyes (§13), the
  120 themes below settle in two passes to six, most in two or three; eight is the bound.
- **Seen, not only told apart.** The focus ring is drawn at least 3 dips wide and outlines at least
  1.5. A knob's arc and a slider's track are grounds as deep as the panel they lie on, so they are
  outlined in the border colour (`theme::kMetricTrackOutline`, which any theme can set).
- **Still itself.** A saturated accent's hue moves by no more than 20°.

A product's own tokens and artwork are the product's to hold. `highContrast` holds what Keel paints.

**Measured.** In `ui_high_contrast_holds_every_pair_at_the_higher_rule_and_keeps_the_hues`, 120
themes are made high-contrast: Keel's dark and light, the eighteen systems and a hundred generated
ones. Every pair holds, for every kind of eyes since §13. The worst words stand at 7.10:1, the accent
at 4.50, an outline at 3.01, and secondary text 2.00 from the text. As rendered
(`keel_visual_showcase_high_contrast_reads`, the showcase's `--high-contrast`), every run of text in
every system, closed and open, stands at least 7.0:1 from nine tenths of its ground, for every kind of
eyes. The lowest is 7.2:1, Retro Laboratory's idle folder tab.

### A button in every state it shows

A button's label used to be measured on its face at rest. But a button also shows its label hovered
and pressed. A raised face, a pill or a keycap is a gradient or a lit top, an outline is the panel
tinted with the lit colour, and glass has a gleam.
- **The model.** `lookContrast` takes the lightest and the darkest of all these faces, over the panel
  at its lightest and its darkest. It uses the same numbers `paintButton` draws with (`detail::button`
  in parametric_look.hpp).
- **The model held to its pixels.** `ui_a_button_s_faces_hold_every_state_it_paints` renders all
  eight shapes, on a pale panel and a deep one, in each of the three states, without the label. No
  pixel where the label goes may lie outside the model's two ends.
- **The panel step.** `readable()`'s panel step now counts an outline's pressed face, since only the
  panel can make room for words that are already white or black
  (`ui_readable_deepens_a_panel_an_outline_button_tints`).

The stricter model moved two designed systems under WCAG AA, each fixed by hand:
- **Blueprint**: the pressed outline, a white tint over the grid under pale-blue type, measured 3.9:1.
  It was 4.2 with the grid's ink deepened (#3a6fb8) and is 4.8 with white type.
- **Toy**: the hovered red pill measured 4.49:1. A deeper red key (#b71f1f) makes it 5.1.

Across a thousand generated seeds, the worst button label is now 4.7:1. It was 6.8 when only the
face at rest was measured.

### What the checks found

Each finding was printed by the build, or seen in a render, at the time:

| What fell short | Found by | What changed |
|---|---|---|
| Ten systems' words below 7:1 as rendered: hovered Reset buttons, a raised or keycap face's gradient at rest | the high-contrast showcase's first run | the button model above; no cast shadows or depth in high contrast |
| Glow in the Dark's placeholder at 6.97, Surreal's open dropdown at 6.89, as rendered | the same run | every word held a tenth past 7:1 |
| Glass's outlines at 2.45:1: a translucent ink | the high-contrast test | outlines and the focus ring made opaque over the panel |
| One generated seed's look short after a second pass over Keel's own widgets | the same test | the two steps alternate until neither moves |
| An outline button's label under white words that could go no further: 6.8, and Blueprint's at 6.7 | the same test | the words move first; then the panel, for an outline's pressed face |
| A disabled button read as an enabled one: Classic Dark's text at 12.2:1, its secondary text at 11.9 | the synth rendered high-contrast, looked at | text to its pole; secondary text 2:1 from it |
| A classic knob's arc and slider's track vanished into the panel, at 1.0:1 | the same render | tracks outlined |

**In a real window.** The poly synth ran in `keel-ui-demo`'s window at 200 %, driven by posted mouse
messages and captured with PrintWindow:
1. The picker's menu opened with Dark checked.
2. Choosing High contrast switched the editor at once and wrote `{"appearance": "high-contrast"}` to
   the synth's `Interface.json`.
3. Opened again, the window came up in high contrast, with that row checked.
4. Choosing Light switched it live and rewrote the file.

The file was the test's own and was removed afterwards.

**Fault injection** (2026-09-30). Fourteen faults, one at a time, each built and run and then put
back byte for byte. Each was caught by the check meant for it. One fault's first form did not build,
since it left a parameter unused; the form that built was caught.

| Fault | Caught by |
|---|---|
| another open editor does not follow a choice | the test of editors following one another: eight checks |
| writing the choice loses the file's other keys | the file test |
| the picker does not follow a choice made elsewhere | the picker test (the picker never shows), and the editor test |
| the CLAP adapter does not remember | `clap_gui_opens_the_editor_in_the_appearance_the_person_chose` |
| the CLAP adapter remembers after it has sized the editor | the same: the editor opens at its default's size |
| the VST3 adapter does not remember | `vst3_view_opens_the_editor_in_the_appearance_the_person_chose` |
| high contrast leaves Keel's own widgets' pairs alone | the high-contrast test: all 120 themes |
| secondary text is not kept apart from the text | the same test: 93 themes |
| the grounds leave no room for secondary text between | the same test: words as low as 3.2:1 |
| the panel step forgets an outline's pressed face | nothing else in the suite; `ui_readable_deepens_a_panel_an_outline_button_tints`, written for it |
| high contrast does not outline tracks | the test of what high contrast takes away |
| a knob's track outlined at no width | the track-outline test |
| Blueprint back to its pale-blue type | `ui_visual_systems_meet_wcag_aa` |
| the button model forgets the hovered face | at first only the high-contrast showcase (Street's hovered Reset at 6.67); then `ui_a_button_s_faces_hold_every_state_it_paints`, on seven shapes |

**NOT VERIFIED, and not built.**

- The standalone shell's and `keel-ui-demo`'s calls to `rememberAppearance` are held by no test. The
  CLAP and VST3 adapters' are.
- No shipping product offers a choice yet; the poly synth example does.
- The operating system's own high-contrast setting was not followed. It is now, since 2026-10-02
  (§15).
- A theme composed from Codex's visual design (`visual::compose`) is drawn by painters whose tokens
  `highContrast` does not hold. That was not tried.
- A choice reaches the other open editors of the product in the same process only. Two hosts running
  at once each read the file when they open an editor.
- In high contrast, Keel's own meter showed its level but not its empty range: its unlit cells are a
  ground as deep as the panel around them. Tracks were outlined for that reason (above), and since
  2026-10-02 the meter's range is too (§15).

## 12. The theme explorer

`keel-visual-showcase --explore [<system>] [--theme <file.json>]` edits a theme with controls on the
showcase's card, and each change shows on the card at once. The card's controls are live: a knob
turns and the dropdown's menu opens. The explorer is a development tool and ships in no product.
Its code is tools/visual_showcase/explorer.cpp.

**Where a theme starts.** From any of the eighteen systems, or from a generated concept (§9) by its
seed: Next concept steps to the following one. Starting again is one step, which Undo takes back.
Open… merges a theme JSON file onto the theme being edited, as one step, and follows the file from
then on: saved from an editor, it shows on the card again. A file that is not theme JSON changes
nothing, and the status line says so.

**What can be changed.** Four pages:
- **Parts.** Whether the parametric look draws the card at all (`look.all`), and each of its sixteen
  parts, every choice offered.
- **Colours.** Keel's twenty colours and the look's twelve inks, each with its swatch over a checker
  so that its opacity shows. One is edited at a time, by hue, saturation, lightness and opacity, or
  typed as `#rrggbb` or `#rrggbbaa`, which takes effect as soon as it is whole. An ink the theme does
  not set shows the colour it follows, and says which.
- **Shape and light.** The look's sixteen metrics and five of the framework's, each a slider in the
  token's own units; an asterisk marks the look's own default.
- **Type.** The four type roles: size, weight, tracking, glow, capitals.

**Undo.** Every change is one step, and Ctrl+Z and Ctrl+Y take steps back and forward. A slider
dragged from press to release is one step however far it travels.

**Readability as it changes.** The panel beside the card lists the look's twenty figures (§9, §10,
§13, §14) against a rule: WCAG AA, Keel's generator's, or high contrast (§11). Each is the least any kind of
eyes sees, and the two that mark a state are colour differences. A pair short of the rule shows in red,
with the figure it needs, and when typical eyes see it well enough the note names the eyes that do
not: "Short of the rule for protanopia". Make readable moves what falls short, as `visual::readable`
does, in one step. Show it high-contrast puts `visual::highContrast` of the theme on the card. Seen
as shows the card as someone with protanopia, deuteranopia or tritanopia sees it, through the
renderer's colour-vision effect (§13). Edits still go to the theme itself.

**What it makes.** Three forms, each from the theme as it stands:
- **Save theme…**: the whole theme as theme JSON (`visual::themeJson`).
- **Save changes…**: only what differs from where it started (`visual::themeJsonChanges`), to merge
  onto that system with `Theme::mergeJson`.
- **Copy code**: C++ that builds the theme from where it started, with the changes merged onto it:

  ```cpp
  Theme theme = visual::systemTheme(visual::System::Neon);
  static_cast<void>(theme.mergeJson(R"keel({ ... the changes ... })keel"));
  ```

**What it is built on.** Two pieces of the library, each tested for itself:
- **The look's vocabulary** (`look::partVocabulary`, `metricVocabulary`, `inkVocabulary`,
  `effectiveInk` in looks.hpp). Every part with its choices, every metric with the range the look
  clamps it to and its default, and every ink with what it falls back to.
  - These are the tables the look reads a theme with, so the explorer can offer nothing the look
    does not draw.
  - The reach test now walks the vocabulary: a choice the look did not parse would draw its default
    and fail.
  - `ui_look_vocabulary_names_every_token_as_the_look_and_its_json_read_it` holds each token under
    its JSON name, through the JSON and back, and each ink to what it follows.
  - Every render of every system, its high-contrast form and the generated concepts came out byte for
    byte the same before and after the look began to read through these tables: 124 PNGs.
- **`visual::themeJsonChanges(base, theme)`**. Merged onto `base`, it gives back the theme as its
  JSON writes it, and a theme against itself writes nothing
  (`ui_theme_json_changes_carry_what_changed_and_nothing_else`, all eighteen systems).

**Verified.**
- `keel_visual_showcase_explorer_check` drives the explorer through its own controls with no window,
  as a person or a screen reader would. It checks every step, 51 of them since §13, and writes the
  renders and the three exports beside them. The steps are:
  - starting from a system and from two concepts;
  - choosing a part;
  - typing a colour, and setting one of its channels;
  - a pointer drag that moves the colour three times and is one step;
  - a metric, and a type role;
  - undo and redo through all of them;
  - a rule missed, and then met in one step;
  - the card shown high-contrast;
  - the card seen as a deuteranope sees it, and typical eyes again;
  - a red that only a protanope cannot see well enough: the note names protanopia, and Make readable
    meets the rule for every kind of eyes;
  - each export read back: the changes merged onto Neon give the theme again, and the code names
    Neon and carries the changes;
  - a file followed through two saves, one of them broken;
  - no look at all.
- The code it copied was compiled into a test and run once: it built the theme, the knob cap and the
  accent included.
- **In a real window**, at 200 %, driven by posted clicks and captured with PrintWindow:
  - a part chosen from its menu changed the card;
  - the Colours page chose a colour;
  - the high-contrast switch restyled the card and its figures;
  - Undo took the change back.

  Save theme… opened Windows' own dialog, titled "Save the theme", suggesting `neon` as Theme JSON,
  and closing it unanswered left the explorer as it was.
- **Fault injection** (2026-10-01). Fourteen faults, one at a time, each built and run and then put
  back byte for byte. Each was caught:

| Fault | Caught by |
|---|---|
| a drag becomes a step per movement | the check: "the whole drag undone in one step" |
| the card is not restyled when the theme changes | the check: five steps that look at the card |
| Undo restores the wrong step | the check: eight steps |
| Make readable ignores the rule chosen | the check: the rule is not met |
| a six-digit colour is not taken | the check: four steps |
| a followed file is never read again | the check: two steps |
| the copied code carries the whole theme, not the changes | the check: the code |
| high contrast is measured as WCAG AA | the check: nothing is short of the rule |
| a short figure drawn in the meters' peak red (4.0:1 on the panel) | the check: the explorer's own ink at 4.5:1 or better |
| Redo is always offered | the check: redone to the end |
| the changes export ignores what the start holds | the changes test (36 checks) and the check (39 tokens counted) |
| the vocabulary lists the pointers as the knob caps | the reach test, and the check |
| `effectiveInk` gives the cap for the key | the vocabulary test |
| the look reads its sheen through the shadow's entry | the button-faces pixel test (§11) |

**Codex's explorer is another tool.** `keel_theme_explorer` (docs/VISUAL_LANGUAGE.md) edits Codex's
visual Design: its palettes and styles, composed into a theme. This explorer edits Keel's looks.
Neither changes the other, and none of Codex's files changed.

**NOT VERIFIED.**
- The Open… dialog was not driven in a real window, and no file was saved through a dialog. The
  open and save paths themselves are checked with no window.
- Ctrl+Z and Ctrl+Y in a real window: posted key messages carry no modifier state.
- The explorer's own text is not measured on its pixels. It is drawn in Keel's dark theme, whose
  words read at 4.5:1 or better on their pixels in the showcase (§9), plus one red of its own,
  measured at 6.6:1.

## 13. Colour vision

A state shown by hue alone is hidden from someone who cannot see that hue. Keel simulates the three
dichromacies, the strongest forms of colour-vision deficiency: a protanope has no long-wavelength
cones, a deuteranope no middle-wavelength ones, and a tritanope no short-wavelength ones. Every
readability figure (§9), every word on the showcase's pixels, and every state the showcase's card
shows are now held for each of them as well as for typical eyes.

### The model

`keel/ui/paint/color_vision.hpp`. Every model works in linear light on sRGB's primaries, and keeps
every grey the grey it is:
- **protanopia and deuteranopia**: Machado, Oliveira and Fernandes's matrices for dichromats
  (IEEE TVCG 15(6), 2009, severity 1.0), checked digit for digit against the authors' own table;
- **tritanopia**: Brettel, Viénot and Mollon's two half-planes (JOSA A 14(10), 1997). In the cones'
  space (Hunt, Pointer and Estévez, normalised to the equal-energy white) each half-plane runs through
  the display's white and one light a tritanope sees as everyone does: 485 nm on one side and 660 nm
  on the other, taken from the CIE 1931 2° colour-matching functions (CIE 018:2019). Machado's authors
  call their own tritan model an approximation, and a 2021 comparison of open-source simulators
  (DaltonLens) recommends Brettel's for tritanopia.

What it offers:
- `seenWith(colour, vision)`: a colour as someone with that vision sees it.
- `contrastSeenWith` and `differenceSeenWith`: WCAG 2's ratio and the CIEDE2000 difference between two
  colours as they see them. For typical eyes the ratio is exactly `visual::contrast`'s, to the last bit.
- `leastContrastSeen` and `leastDifferenceSeen`: the lowest of the four kinds of eyes. That is what
  the readability rule now holds.
- `labOf` and `colorDifference`: CIE L*a*b* and CIEDE2000 (Sharma, Wu and Dalal, 2005).

The tests check each model's structure against its published definition, not one output of it
(`color_vision_test.cpp`):
- every grey moves by less than 1e-6;
- every colour a protanope or a deuteranope sees lies on one plane through black and white, within
  3.3e-5, and a colour moved along the matrix's fold is seen unchanged;
- a tritanope sees the 485 and 660 nm lights as they are, each on its own side of the dividing plane,
  and every colour keeps its long- and middle-wavelength signals, within 1e-7, and with them its
  luminance;
- red's luminance is 0.2126 to typical eyes, 0.1143 to a protanope and 0.2784 to a deuteranope;
- CIEDE2000 meets eight of Sharma's test pairs to 5e-5, and sRGB red is L* 53.2408, a* 80.0925,
  b* 67.2032.

### On screen

`LayerEffect::colorVision(vision)` draws a layer as someone with a dichromacy sees it, pixel by pixel,
from the model's own numbers: the renderer sets them once in a constant buffer. `Element::setLayerEffect`
puts any layer effect on an element and its subtree; typical eyes are no layer at all.
- **Exact to the model.** On the software backend, every pixel of the 216 colours of a six-step cube
  and a gradient lands within 1/255 of the model, for each dichromacy
  (`gpu_a_colour_vision_layer_shows_each_pixel_as_the_model_sees_it`).
- **Partial frames.** Each pixel depends on that pixel alone, so a partial frame inside such a layer
  redraws its region and nothing more, and matches a whole frame exactly (§3). The test first used a
  colour exactly between two 8-bit steps, 0.9 of 255, which the software rasteriser rounds one way in
  a whole frame and the other in a partial one; the layer itself was exact.
- **Where it shows.** The explorer's Seen as (§12), and the showcase's sheet of each card as each kind
  of eyes sees it (`--colour-vision`).

### Every figure, for everyone

§9's figures are now the lowest any of the four kinds of eyes sees: `lookContrast(theme)`, and
`lookContrast(theme, vision)` for one kind. `readable()`, `highContrast()` and the generator hold them,
and the showcase reads every word on its pixels the same way. Which of two colours is the lighter is
still asked of typical eyes.

§9 claimed that a pair held at 3:1 still reads for someone who cannot tell its two hues apart. The
claim held only in part. A protanope sees red with little of its light: a red arc that typical eyes
see at 4.67:1 on near-black stands at 2.92:1 for them, and `readable()` now lifts it to #ff5151,
4.22:1 for them (`ui_readability_holds_for_every_colour_vision`).

Measured for every kind of eyes against WCAG AA, eleven of the seventeen systems that name a look fell
short. Each was changed by hand, its character kept. Figures are ratios; "typical" is what typical
eyes saw of the same pair.

| System | What fell short, for whom | What changed | After |
|---|---|---|---|
| Holographic | lit on unlit 2.7, protanopia (typical 3.1): a protanope sees a blue-violet lighter | a deeper violet, #6447e0 | 3.6 |
| Retro Laboratory | lit on unlit 2.8, deuteranopia (3.2): a deuteranope sees red lighter | oxblood ink, #a02a18 | 3.5 |
| Retro Digital | meter 2.8, protanopia (4.0) | the peak's LED toward orange, #ff5a46 | 3.6 |
| Industrial | pointer 2.8 and meter 2.4, protanopia (3.1, 3.3) | a darker nut; warning lamps in yellow, orange and coral | 3.6, 3.7 |
| Art Brut | lit on unlit and meter 2.8, deuteranopia (3.3) | deeper paint, #b8221a | 3.6, 3.6 |
| Street | lit 2.8, protanopia (3.4) | a lighter spray pink, #ff8cc2 | 3.5 |
| Psychedelic | button 4.2, deuteranopia (4.6); meter 2.8, protanopia (3.7) | deeper pills, #8c1c5e; a coral peak | 5.2, 4.3 |
| Bio-Organic | meter 2.4, protanopia (3.4) | a coral peak, #ff7a7a | 4.2 |
| Minimal Luxury | meter 2.8, protanopia (3.9) | a muted coral peak, #f2766b | 4.3 |
| Toy | button 4.4, deuteranopia (5.1); meter 2.9, protanopia (3.4) | a deeper red pill, #9c1a1a; a paler peak | 5.3, 3.9 |
| Blueprint | button 4.4, protanopia (4.8): a protanope sees the blue lighter | a deeper blue, #10418a | 4.7 |

### States, on the pixels

A pair can meet every figure while what changes between two states of a control is a hue alone
(§11's lesson again). The showcase's `--colour-vision` draws the card twice for each state and
compares the two drawings pixel by pixel, over the part of the card that state changes, as each kind
of eyes sees them. The states are the three knobs' values, two switches turned off and on, the slider's
value, both pairs of meters, the selected tab, the button's focus and the text field's, and the open
menu's highlighted row and its checked choice.

A state reads for a kind of eyes when 12 square dips, a mark 2 dips by 6, change by one of these:
- **3:1 in light**, WCAG 2's figure for a state shown by more than hue (success criteria 1.4.1 and
  1.4.11). Such a state reads for every eye there is.
- **A CIEDE2000 difference of 10 in colour**, plainly another colour. Typical eyes see Bright Studio's
  pale-blue highlight on white 14 apart, while the two stand only 1.5:1 in light. Whether a dichromat
  still sees it is what the simulation answers.

The figure of 10 is a judgement, recorded here: about 1 is just noticeable side by side, and 10 is a
colour no one would take for the other at a glance. The test runs at 100 %, where marks are thinnest.
ctest runs it on the systems, on them made high-contrast and on twenty-four concepts. A state that does
not read for some kind of eyes fails the build.

**What it found.** The first run counted 103 states short. Two kinds of failure were the check's own:
- the meters' new levels had moved less than one LED segment;
- light alone was too strict a test: every menu tinted on fill failed it for typical eyes too, while
  plainly visible.

With the meters moved further and colour counted, nine states were left, each a hue some eyes cannot
see. Two more kinds of fault were found in the model, behind them:

| What hid a state | From whom | Found by | What changed |
|---|---|---|---|
| Menu highlights a hue alone: Street's mauve as dark as its concrete, Toy's purple on blue, Psychedelic's violet | protanopia, deuteranopia | the pixels | a plum lighter than the concrete, #8e5c86; a deep blue, #10307a; a lighter violet, #7a3aa8 |
| Holographic's and Surreal's tinted rows on glass | tritanopia | the pixels | a lit bar marks the row (`look.menu.highlight` bar) |
| Surreal's lamps stood 1.5:1 in light between on and off, shown by hue, where the model said 3.1: the lens off was the lit colour darkened, and the lit violet is itself deep | everyone, in light | the pixels | the lens off is the unlit ink, held 3:1 from the lit (the look); the lamp is measured in its key (the model) |
| Surreal's dots stood 1.4:1 from their ghosts where the model said 3.8: a lit cell is a light and added the pale glass's light to itself | protanopia, first | the pixels | a cell is a light only where it is lighter than the panel, and ink, covering, where darker (`meterGlows`, the look and the model alike) |
| Two concepts' selected tabs, a box and a folder on faces near the panel's colour | everyone | the pixels | two new figures (below), and `readable()` steps that hold them |
| Bio-Organic's menu rows 4.41:1 over the membrane's walls, Glow in the Dark's placeholder 4.49:1 | deuteranopia | words on the pixels | darker walls, #369872; lighter secondary text, #7aa57f |

**Two new figures.** `tabShows` and `highlightShows` say how different the selected tab and the
highlighted row look from what is not. Each takes the best mark its style draws:
- an underline's or a segment's lit bar;
- a pill's, a box's or a folder's face, or its outline;
- a fill's tint, or a bar's or an outline's lit line.

Both are held to a CIEDE2000 difference of 10 (`ReadabilityRule::shows`), for every kind of eyes, and
the generator holds them a unit past it. What made the figures trustworthy:
- **Hairlines at half strength.** An outline is a hairline, and at 100 % a hairline can fall across two
  pixels, half in each. At full strength, two of a hundred concepts' outlined tabs passed in the model
  and showed a deuteranope 4 and 7 square dips on their pixels.
- **Glass at both ends.** Marks on glass are taken at its lightest and its darkest, since glass shows
  whatever is behind it; on an opaque panel they stand on its colour.
- **A margin for 8 bits.** A concept whose tabs stood exactly 10 apart lost the margin when drawn to
  8 bits, so generated marks are held at 11.

Four designed systems leaned on a hairline alone for the selected tab once hairlines counted half:
- Ultraviolet: a pill a violet lighter than the field, #3a2466;
- Bio-Organic: a pill a green lighter than the membrane, #225a4d;
- Street: black outlines;
- Surreal: underlined tabs, and its sticker back to cream.

**What `readable()` gained** (§9). These keep generated and edited themes readable for everyone:
- **The cap gives way.** A cap that leaves its pointer no room for every eye at once moves away from
  the pointer's side; a red cap is light to typical eyes and dark to a protanope's.
- **The outline marks a tab.** An outline marks a tab whose face the words hold too near the panel.
- **A faint tint is laid on fully.** A highlight too faint to show at its opacity is laid on fully.
- **A walk that cannot reach lands on its pole**, so asking again changes nothing. Before this, one
  that stopped just short crept on at every pass: in `highContrast()`, the text on a magenta accent
  that no colour could hold at 7:1 for typical eyes and a protanope at once walked toward black for
  ever, down into denormal floats.
- **High contrast places secondary text exactly.** Its window there is a fiftieth wide (7:1 from every
  ground, 2:1 from the text), and a whole step carried it across and back at every pass. The step
  that keeps it 2:1 from the text now goes no further than it must. Taking every eye, the high-contrast
  themes settle in two to six passes, and eight is the bound.

### Measured

Each figure below is from the build's own output on 2026-10-01, for every kind of eyes.
- **The seventeen systems** meet WCAG AA pair by pair. The closest to it:
  - Industrial's and Toy's secondary text at 4.5:1;
  - at 3.1:1, Retro Digital's lit colour, Surreal's lit on unlit and Bright Studio's meter.

  `ui_visual_systems_meet_wcag_aa` prints, for each system, the pairs a dichromacy sees closer than
  typical eyes do.
- **A thousand generated seeds** meet the generator's rule (§9 lists the worst of each pair); the
  selected tab and the highlighted row stand 11.0 apart at the least.
- **120 themes made high-contrast** hold every pair. The worst words stand at 7.10:1, the accent at
  4.50, an outline at 3.01, and secondary text 2.00 from the text.
- **Words on their pixels**, the lowest run of each:
  - the systems: 4.5:1 at 100 % and at 200 %, Toy's secondary text;
  - made high-contrast: 7.2:1;
  - a hundred concepts: 4.6:1.
- **Every state reads.** Every state of every card reads for every kind of eyes, by light or by colour:
  - the systems: 936 checks, 872 by light and 64 by colour alone;
  - the systems made high-contrast: 892 and 44;
  - twenty-four concepts: 1,176 and 72;
  - a hundred concepts: 4,826 and 374.
- **The model against the pixels.** A lit and an unlit meter cell, segments and dots, as light and as
  ink, on a pale panel and a deep one, stand as far apart on their pixels as the model says, within
  1 %. So does a lamp's lens, on and off (`ui_lit_and_unlit_parts_are_drawn_as_the_model_reads_them`).

**Fault injection** (2026-10-01). Seventeen faults, one at a time, each built and run against the check
meant to catch it, and put back byte for byte. Fifteen were caught:

| Fault | Caught by |
|---|---|
| a protanopia coefficient off by 0.05 | the model's tests: greys move, the plane and the fold |
| the tritan half-planes swapped | the model's tests: the anchors and the half-planes |
| the renderer draws a colour-vision layer as it is | the GPU test: 255/255 from the model, no pixel changed |
| a colour-vision layer takes a partial frame whole | the GPU test: the region drawn grows to the whole layer |
| readability sees with typical eyes only | the every-vision test: 54 checks, and the protanope's red never lifted |
| a lit cell's light not added in the model | the model-to-pixel test: deep cells 2.24 and 8.14 in the model, 2.54 and 8.77 drawn |
| a lamp off drawn as its lit colour darkened | the model-to-pixel test, once its colours were changed: 4.62 drawn, 1.62 in the model. Its first colours made the old lens and the unlit ink look alike, and it passed |
| an outline counted at full strength | a test of the marks written for it: 40.68 where half strength is 16.95. Nothing else caught it, since generated marks held a unit past 10 cover the two concepts that showed the need |
| a selected tab marked by its face alone | the systems' test: five systems short |
| `readable()` never moves an edge to mark a tab | the generator test: seeds from 8 on short |
| a faint highlight never laid on fully | the generator test: eight seeds, their highlighted words from 3.6:1 |
| Street's first highlight back | the systems' test (5.0 apart), and the colour-vision check: nothing changes for a protanope or a deuteranope |
| a layer effect set without a repaint | the scene test |
| Seen as never reaches the card | the explorer check |
| marks on glass read on its flat colour | the marks test: 22.52, the flat figure, where both ends of the glass give 5.76 |

Two were not caught by any test, and their effect was measured instead:
- **A walk that cannot reach stops short of its pole.**
- **High contrast steps secondary text back a whole step.**

Without either, high contrast still meets every pair, and a theme made high-contrast twice is still
itself. What they buy is settling. With both, every one of the 120 themes settles in two to six
passes. Without the exact step, one needs all eight, at the bound. Without either, 40 never settle
within eight, and creep on below what 8 bits can show.

### NOT VERIFIED, and not built

- **The milder forms.** Protanomaly, deuteranomaly and tritanomaly are not simulated. Each is a milder
  form of a dichromacy, and what reads for the dichromat is taken to read for it.
- **Monochromacy** is not simulated. A state that reads by light reads for it; those that read by
  colour alone may not. They are 64 of the 936 checks on the systems' cards.
- **Real eyes.** No one with a dichromacy has looked at Keel's pictures. The models are the published
  ones, held to their own definitions.
- **The card, at 100 %.** The states are checked on the showcase's card, its layout fixed, at 100 %. A
  product's own layout can put a hairline anywhere, which is why a hairline counts at half; 200 % is
  not run.
- **Disabled and pressed.** A disabled control's state and a pressed button's are not checked. WCAG
  exempts what cannot be used, and a press shows only while it lasts.
- **One backend.** The colour-vision effect was measured on the software backend. The GPU at hand runs
  the same shader, and was not measured.
- **Codex's painters.** A theme composed from Codex's visual design is drawn by painters whose tokens
  the readability model does not read (§11); colour vision is held for Keel's looks and widgets only.

## 14. Popups, lists and scroll bars

After §10, three things still drew themselves the same way in every system:
- the frame a menu, a dropdown's list or a sheet opens in;
- the box a list, a tree or a table shows its rows in, and the rows themselves;
- the bar of whatever scrolls.

A Neon editor's preset list was Keel's grey well with a grey thumb. These take looks now.

### What each hands its look

| Widget | Part | Box | State |
|---|---|---|---|
| a `Popup`'s panel: a dropdown's list, a context menu, a sheet | `Popup` | the panel | the panel's own tone, radius and seed |
| `ListView` (and `TreeView`, which is one), `TableView` | `List` | its bounds | enabled |
| each row in view; a list's section titles, a table's column titles | `Row` | the row's band: two dips in, and short of the bar | `checked` (chosen), `hovered`, `header`, `index`, focused, enabled |
| the bar of a list, a table, a text area, a menu; both bars of a scroll view | `Scrollbar` | its track | `origin` and `value` (where the thumb starts and ends, 0..1), `vertical`, `pressed` (held), enabled |

The widgets keep their geometry. A row's band and a thumb are exactly where the widget hit-tests
them, so a look changes the picture and never what a click does. A look that does not paint a part
leaves the widget to draw it as it always has. A popup's frame falls back to the panel's look where
no look paints popups (`Panel::setPopupFrame`). `LookState` gained one member, `header`; `index`,
`checked`, `origin` and `value` say what they mean for rows and bars.

### The choices

| Token | Choices |
|---|---|
| `look.popup.frame` | panel (as the editor's panels), card (lifted on a shadow of its own, no outline), glass (frosted over the editor), outline (drawn round in the lit colour, glowing inward where the look is lit), sketch |
| `look.list.rows` | plain, stripes (every other row with the text's colour laid over it at 6 %), rules (a hairline under each row) |
| `look.list.header` | rule (titles over a hairline), band (on the text's colour at 12 %, over a hairline), plain |
| `look.scrollbar.style` | overlay (the thumb at 60 %, 85 % while held, nothing behind it), groove (the lit thumb in the unlit colour laid on the panel), glow (the lit thumb, glowing), rail (a solid thumb across a hairline), sketch |

- **A list is a large well.** Its box takes the field shape (§10), so a list matches the fields
  beside it. A pill list is rounder than a box but never a capsule; an underline list has no box, its
  rows on the panel over a rule.
- **A chosen row is marked as a highlighted menu row is** (`look.menu.highlight`). The row under the
  pointer takes the highlight at a quarter. A chosen row looks the same whether or not the list has the
  keys: the focus ring says which control does.
- **Two inks are new.** `look.popup` is the face of a frame that is not a panel; `look.thumb` is the
  thumb, lit where it lies in a groove or glows, the mark's colour otherwise.
- **A groove is opaque.** Its colour is the unlit ink laid on the panel, so its thumb stands as far
  from it over a list, a popup or the panel itself, and the model reads one pair.

### One ink outset for a widget that paints several parts

A list paints its box, each row and its bar, and each can reach past its box by a different amount.
Each look's reach was the widget's ink outset as it painted, so the outset changed at every part.
Changing it asks for another paint, so a scene with a list in it would never have been still. A widget that
paints several parts now gathers their reaches and sets the largest once (`detail::paintLookPart`):
a list, a table, a text area, a menu and a scroll view.
`ui_lists_tables_menus_and_scroll_views_hand_a_look_their_parts` holds each part's box and state, the
thumb on its track at the top and at the end, a bar across as well as down, the largest reach as the
outset, and a scene that is still after a second paint.

### Readability

Five figures join §9's:
- **`popup`, `popupMuted`**: a menu's words and its secondary words on its popup's face. A panel
  frame's face is the panel, at its lightest and darkest. Glass is read over the editor within a fifth
  of its colour, as a glass panel is read over scenery. The others lay `look.popup` over the panel.
- **`row`, `rowMuted`**: a list's text on its well and on a stripe; its secondary text there, and its
  titles on their band.
- **`scrollbar`**: the thumb against what it lies on. That is the panel, where a view scrolls; a list's
  or a text area's well; and a menu's popup. A groove's thumb is read against its groove.

`highlight` and `highlightShows` now hold over every ground a highlight is drawn on: a menu's popup
and a list's well and stripes. `ui_lists_popups_and_scroll_bars_read_the_faces_they_are_drawn_on`
gives each face its words' own colour and expects the figure to fall to 1:1, as §10's test does.
`ui_a_scroll_thumb_is_drawn_as_the_model_reads_it` reads four styles' thumbs back from their pixels
on a pale and a deep panel. Each stands within 1 % of the model's figure, from 3.29 to 14.36.

**What `readable()` gained.** Each new face moves for the words on it:
- the popup's face for a menu's words and secondary words;
- the well for a list's rows, stripes and titles too;
- secondary text for its popup and list faces;
- the highlight on every ground.

The thumb comes last, in an ink of its own, set only if the one it takes falls short. Moving it moves
nothing else. High contrast turns a glass or card popup into an outlined one, since glass and shadow
have gone, and a floating thumb into a solid one on a rail.

**The generator.** Each material family draws a frame, rows, titles and a bar. They are drawn after
every earlier choice, so a seed names the concept it named before (seeds 1, 2 and 3 are checked by
name). One rule keeps what is generated readable: **a highlight the walks cannot settle is sought
round the colour wheel.** A list's well and a menu's popup can lie on either side of a highlight in
light. A walk toward white or black then finds no colour that carries the row's words and stands
apart from both grounds; another hue can. From the lit colour's hue outward, at the lightness the
words want first, the first fill that holds is kept (`settleHighlight`). `readable()` keeps its own
promise, to move colours toward white or black. This one is the generator's, which designs.

A second rule laid a vivid ground's floating thumb in a groove, since no thumb at 60 % stands 3:1 from
a ground near a fifth of white's luminance. No seed needed it: twenty thousand seeds without it met
the rule, every figure's worst exactly as with it, the thumb's at 3.0:1 (2026-10-02, §15). It was
removed.

### A wider run of seeds

A thousand seeds met the rule, and twenty thousand did not. Four failed:
- **Three from before lists** (seeds 5316, 10209, 19691): folder tabs on a pale panel. The key step
  asked the key to carry the tab's words and mark the tab against the panel, and it could not do
  both. It went to black for the mark, the title stood 1.4:1 on it, and secondary text then went to
  white to read on the idle tabs and stood 1.1:1 on the panel. Now a pill's, a box's or a folder's
  key that cannot do both keeps its words, and the edge marks the tab, as it was meant to.
- **One from this section** (seed 7307): the text step had been asked about the popup's face and a
  list's rows as well. A pale well, which the step after deepens, took the text to the other pole,
  2.5:1 on its panel. That step is back to the buttons it was for.

All four are now checked by name, and all twenty thousand seeds meet the rule; the hue search
settled 103 of them. The test runs the first thousand every time; the twenty thousand were run
once, and are recorded here.

### What the systems chose

| System | Popup frame | Rows | Titles | Scroll bar |
|---|---|---|---|---|
| Bright Studio | card | plain | rule | overlay |
| Neon | outline | rules | rule | glow |
| Glow in the Dark | outline | rules | rule | glow |
| Ultraviolet | outline | plain | plain | glow |
| Glass | glass | plain | plain | overlay |
| Holographic | glass | stripes | plain | overlay |
| Retro Laboratory | panel | rules | band | rail |
| Retro Digital | panel | stripes | band | groove |
| Industrial | panel | stripes | band | groove |
| Art Brut | sketch | rules | rule | sketch |
| Street | sketch | plain | plain | sketch |
| Psychedelic | card | stripes | plain | glow |
| Bio-Organic | card | plain | plain | groove |
| Minimal Luxury | outline | rules | rule | rail |
| Toy | card | stripes | band | groove |
| Blueprint | outline | rules | rule | rail |
| Surreal | card | plain | plain | rail |

Classic Dark names no look; its widgets draw themselves as before, and a table's rows are now cut at
its titles there too. Six systems were changed by hand where a new figure fell short:
- **Glass**: menus on smoked glass, as its buttons are. On the clear raised ink a menu's words stood
  4.3:1, its secondary words 3.5:1, a highlighted row's 2.9:1 and the thumb 2.3:1.
- **Psychedelic** and **Toy**: a popup ink of their own, as their tooltips have. Their raised inks
  are the orange of the domes and the yellow of the caps.
- **Retro Digital** and **Industrial**: secondary text a step lighter. On the band their titles sit on
  it stood 4.1:1 and 4.0:1.
- **Toy**: a highlight deeper than its first navy, which stood out from the blue panel menus once
  opened on, but only 4.4 apart from its deep blue list and card.
- **Surreal**: a solid thumb on a rail. One laid on at 60 % stood 2.8:1 where its milky pane is
  darkest, over its own shadow.

The thumb's strength was itself a finding. At a half, black on white stood 3.3:1, and Holographic's
thumb 2.6:1 on its pane's darkest end; at six tenths a pole reaches 3:1 on every dark and every pale
ground.

### Found on the way

- **A crash in the Guarded build, from MSVC's optimiser.** `readTokens` chooses the pointer's
  fallback, and now the thumb's, between two of its colours on a condition. MSVC copies the one
  chosen with an aligned 16-byte load (`movaps`), though a colour is only 4-byte aligned. At 448
  bytes every token struct had happened to land 16-byte aligned. At 484 a temporary in
  `lookContrast` did not, and every test that measured a theme crashed. The faulting instruction was
  found from the event log's offset with `llvm-symbolizer` and `llvm-objdump`. clang-cl under
  AddressSanitizer ran the same code clean. The struct is now aligned to 16 bytes, so every one of
  them is.
- **A table's rows painted over its titles.** A row scrolled partly up under the column titles was
  cut only at the table's edge, so its band and its words lay over the titles. Rows are now cut where
  the titles end (`ui_a_table_s_rows_never_paint_over_its_titles`). The test once passed with the
  fault, because choosing its first row scrolled it back into view at the next paint; it now
  chooses a row already in view and checks the scroll held.
- **A rough panel edge reached past the panel's outset.** A line drawn by hand overshoots its
  corners, and nothing counted that for a panel's rough edge. Lit, a glow's reach hid it; unlit, the
  points steering it lay up to six dips past what was repainted, at full roughness. The reach now
  counts it (`sketchReach`).
  `ui_hand_drawn_outlines_stay_within_their_reach_unlit` measures every hand-drawn outline's control
  points, with half its stroke, against its element's ink. A curve lies inside its control points.
  A recording's own bounds were no measure here: they widen a stroke for mitred joins that a
  round-capped line never makes.
- **A list allocated a path for each disclosure triangle, each frame.** It keeps one now.
- **A list's inset shade lay on its first row.** Shaded as deep as a field's, a high-contrast list's
  title stood 6.6:1 on its pixels. A list's shade now stays in the margin above its first row.
- **Glass frosts what lies under it, and the card's list lay under a tooltip.** A generated glass
  tooltip frosting the new list stood its words 4.4:1 where the model reads the panel behind it. The
  list moved lower on the card, three rows tall.

### Measured

Each figure is from the build's own output on 2026-10-02, for every kind of eyes.
- **The seventeen systems** meet WCAG AA on all twenty figures. The closest on the new ones:
  - Holographic's list secondary text, at 4.5:1;
  - Bio-Organic's highlighted row, at 4.5:1;
  - Retro Digital's thumb, at 3.2:1, and Holographic's, at 3.3:1;
  - Ultraviolet's highlighted row, standing 10.7 apart.
- **A thousand generated seeds** meet the generator's rule, and twenty thousand did once (above).
- **120 themes made high-contrast** hold every pair: words at 7.10:1 at worst, the accent at 4.50, an
  outline at 3.01, secondary text 2.00 from the text, as before.
- **Words on their pixels**, the lowest run of each:
  - the systems: 4.5:1 at 100 % and at 200 %, Toy's secondary text, as before;
  - made high-contrast: 7.1:1, Retro Laboratory's list;
  - twenty-four concepts: 4.6:1.
- **Every state reads**, the list's chosen row and where its thumb stands among them, for every kind
  of eyes:
  - the systems: 1,080 checks, 989 by light and 91 by colour alone;
  - made high-contrast: 1,004 and 76;
  - twenty-four concepts: 1,348 and 92.
- **The thumb on its pixels** stands within 1 % of the model's figure, four styles on a pale panel
  and a deep one.
- **In a real window.** Neon, Retro Laboratory and Toy in the showcase's live window, captured with
  PrintWindow at 300 %. Each drew its list, its title, its chosen row and its bar at rest. Each
  opened its menu in its own frame: Neon's glowing outline, the Laboratory's printed panel, Toy's
  lifted card. And each chose a row by a click and scrolled to the list's end by the wheel, the thumb
  following.

### Fault injection

Twenty-one faults (2026-10-02), one at a time, each built and run against the check meant for it,
and put back byte for byte. Twenty were caught, three of them only after their check was sharpened:

| Fault | Caught by |
|---|---|
| a widget sets its outset part by part | the parts test: the outsets and a scene that is never still |
| a list hands its look the whole row, not the band | the parts test |
| a list places its thumb from the wrong origin | the parts test |
| a popup's frame never asks for the popup look | the parts test |
| the model reads a card popup on the panel | the faces test, every frame: 1:1 expected |
| the model forgets a striped list's stripes | the faces test |
| the model reads a thumb on the panel alone | at first nothing, though the 24 concepts' states still read; then the faces test, the thumb in a list's and a popup's colours |
| `readable()` never moves the thumb | the faces test, and the generator test: seven seeds short |
| `readable()` moves the mark for the thumb | the faces test: still short, and something else moved |
| high contrast keeps a floating thumb | the high-contrast test |
| the generator draws once more before the name | the generator test: the first three seeds renamed |
| a groove drawn in its translucent ink | at first nothing, its test's list having no well; then the thumb-on-pixels test, its groove in a well |
| a list's inset shaded as deep as a field's | the showcase, made high-contrast: the list's title 6.58:1 |
| the key goes on for the mark at the words' cost | the generator test: the three seeds from before lists |
| the text moves for a list's rows | the generator test: six seeds, their text at 2.0 to 2.5:1 |
| a table's rows cut only by its box | at first nothing, its scroll undone by a reveal; then the table test |
| the generator never seeks a highlight round the wheel | the generator test: four seeds |
| a floating thumb at half strength | the systems' test: Holographic |
| the token struct no longer aligned | every test that measures a theme: the crash |
| a list's chosen row drawn only under the pointer | the colour-vision check: no change for any eyes, in every system |

One was not caught: the generator's rule that laid a floating thumb in a groove on a saturated
ground. At six tenths no seed of the thousand needed it. Run over twenty thousand on 2026-10-02, none
did, and the rule was removed (above).

### NOT VERIFIED, and not built

- **A tree's disclosure triangles** are drawn by the list, in secondary text, not by the look. The
  list's secondary-text figure holds them.
- **A menu's own bar**, three dips wide, is drawn by the look but never shows on the card: its menu
  is never long enough to scroll there.
- **Disabled rows** are drawn in secondary text, which `rowMuted` holds, and were not looked at.
- **The glass popup** is read over the editor within a fifth of the panel's colour. A product's own
  artwork under a menu is the product's to measure, as scenery under glass is (§9).

## 15. Windows' high contrast, and a meter's range

A person who needs more contrast than most can turn on one of Windows' contrast themes, which every
application is asked to follow. Until 2026-10-02 a Keel product that offered a high-contrast
appearance waited to be asked for it in its own picker. Keel's own meter, made high-contrast, showed
its level but not its empty range.

**What the system asks.** `SystemPreferences` (keel/ui/core/scene.hpp) is what a person asks of
every application through their operating system; for now, `highContrast`. A scene holds the
preferences its host last read. It tells its observers when they change, and never when they are
set again as they were. Only a host reads them:
- **A window.** A `Window` puts them on its scene when it is made, again on `WM_SETTINGCHANGE`,
  `WM_SYSCOLORCHANGE` and `WM_THEMECHANGED`, and at every tick. An embedded window hears those
  messages only if its host passes them on, so the tick is what it can count on.
- **The side that opens an editor for a person.** The VST3 and CLAP adapters, the standalone shell
  and `keel-ui-demo`'s window put them on the editor's scene before they remember the person's
  appearance and size the editor, since another appearance can want another size.

A scene in a test or an offscreen render is asked nothing, so what it draws does not depend on the
machine it is drawn on. `platform::systemPreferences()` reads Windows (`SPI_GETHIGHCONTRAST`).
`platform::setSystemPreferencesForTesting` makes it answer a test's preferences instead, so no test
reads the machine's or changes them.

**What a product does.** It marks one of its choices for high contrast:

```cpp
appearance().offer({{"dark", "Dark", Theme::defaultDark()},
                    {"light", "Light", Theme::defaultLight()},
                    {.id = "high-contrast", .name = "High contrast",
                     .theme = visual::highContrast(Theme::defaultDark()), .highContrast = true}});
```

A product that marks none is unaffected, and no shipping product offers an appearance yet. The poly
synth marks its high-contrast dark.

**Two choices, kept apart.** While the system asks for high contrast, the marked choice is on,
unless the person chose another at such a time. That choice is kept for those times alone, under
the interface file's `appearanceHighContrast` key, beside `appearance`. When the system stops
asking, the person's other choice comes back.
- A person who needs high contrast everywhere gets the product's without looking for it.
- A person who prefers the product's own colours chooses them once while Windows asks. What they
  chose for the rest of the time is left alone.
- Every open editor of the product keeps a choice made in another, in the slot it was made for.

An `Editor` wires it: its scene's observer tells its appearance (`Appearance::followSystem`), and
the picker shows whichever choice is on.

**Found on the way.** An editor that followed another editor's choice only put it on, and did not
keep it. When its product offered its choices again, it went back to the one it had read when it
opened. It keeps it now (`ui_appearance_an_editor_keeps_what_it_followed_from_another`).

**A meter's range.** A theme that outlines a knob's and a slider's track
(`theme::kMetricTrackOutline`, which high contrast sets) now outlines each of a meter's bars too, in
the border colour, which high contrast holds 3:1 from every ground. It does for Keel's own meter and
for a look's, in each of its three styles. The edge lies inside the bar, over the level's edge. The
two dips between channels and the margin round the meter stay bare, so nothing is drawn outside the
meter, and a look's reach is unchanged.

**Found on the way: a look's meter showed no range either.** The outline was first written for
Keel's own meter, which the request named. Measured on its pixels, made high-contrast, a look's
meter was no better off: its empty range stood 1.23 to 1.64:1 from the panel in the seventeen systems
that name a look, and 1.00 to 2.22:1 in twenty-four generated concepts. In six of those it stood at
1.00:1 and could not be seen at all. A look reads the metric now, as Keel's own widgets do.

### Measured

Each figure is from the build's own output on 2026-10-02.
- **The window.** It read the preferences at creation. Each of the three messages turned them off and on
  again: six changes, each told once, and a message that changed nothing told nobody. An embedded
  window with a 10 ms tick found a change by its tick alone.
- **The editors.** While the test held high contrast, the VST3 view and the CLAP editor opened at
  500 dips wide, the marked appearance's own size. They opened at 300 in the one the person kept for
  those times, and at 300, the default, when nothing was asked. The poly synth turned to its
  high-contrast dark and back to Dark.
- **A meter's empty range in high contrast**, on its pixels at 200 %, over Keel's dark and light, the
  eighteen systems and twenty-four generated concepts. Keel's own meter stood 4.76:1 from its panel at
  least. A look's stood 3.82:1 at least (Yellow Mill, seed 21).
- **In a real window.** The poly synth in `keel-ui-demo`'s window at 200 %, opened in its
  high-contrast appearance and captured with PrintWindow. Both bars of its output meter are framed
  their whole height, and the gap between them is bare. The window kept its choice in a folder of the
  run's own, which was removed.
- **Twenty thousand generated seeds** without the vivid groove rule meet the generator's rule (§14).

### Fault injection

Twenty-one faults (2026-10-02), one at a time, each built and run against the check meant for it,
and put back byte for byte. Each was caught.

| Fault | Caught by |
|---|---|
| a scene tells its observers when nothing changed | the scene's preferences test |
| a scene calls every observer it had, from a copy | the same: one removed before its turn was called |
| a window does not read the preferences when it is made | the window's preferences test, the top-level and the embedded window |
| a window ignores the system's messages | the same: three messages, each missed |
| the tick does not read the preferences | the same: the embedded window never followed |
| the read ignores what a test set | the window test, and the VST3 view's |
| an appearance never follows the system | three appearance tests |
| a product that marks nothing follows anyway | the following test: the unmarked product |
| a choice made for high contrast is written as the other | the following test: the file's two keys |
| leaving high contrast puts the default on | the following test, and the test of editors keeping what they follow |
| an editor only puts on what it follows | the test of editors keeping what they follow |
| remembering reads no choice for high contrast | the following test, and the CLAP editor's |
| an editor does not tell its appearance | the editor test, and the poly synth's |
| the VST3 view reads the preferences after it sizes the editor | the VST3 view's high-contrast test: 300 wide, not 500 |
| the CLAP editor never reads the preferences | the CLAP editor's high-contrast test |
| Keel's own meter draws no outline | the meter test, and the high-contrast meter test |
| a meter's outline drawn outside its bar | the meter test: ink in the gap and outside the meter |
| the poly synth marks no high-contrast choice | the poly synth's high-contrast test |
| a look's meter draws no outline | the high-contrast meter test: a look's at 1.00:1 |
| a look never reads the track outline | the same |
| a finished job wakes no waiter (the waiter test, below) | the waiter test: both waits ran their whole minute |

**The waiter test.** `jobs_a_waiter_is_woken_when_the_job_ends_not_at_its_deadline` failed two gates on
2026-10-02, this one's and UnReal Reverb's: a 30 ms job's wait took 2.4 and 2.6 s against a 2 s bound.
The job pool's threads run below normal priority, and anything filling the processors at normal priority
or above holds them off. UnReal Reverb's very likely came from another session's test loops, whose
workers spun at high priority; what held this one is not known. Its waits now have a minute, and each must return
within half of it: 30.8 ms on a quiet machine, and with the wake removed, 60,012 ms.

### NOT VERIFIED

- **The real switch.** No test turned a contrast theme on: that changes the machine's settings for
  every application on it. The messages were sent to the windows directly, with the preferences held
  by the test. That Windows sends a top-level window these three messages when a person turns a
  contrast theme on or off comes from its documentation, not from a run here.
- **Hosts.** Whether Ableton Live, or any host, passes those messages to an embedded editor was not
  tried. The tick reads the preferences whatever the host does, at the editor's tick rate.
- **The read with high contrast on.** `systemPreferences()` matched `SPI_GETHIGHCONTRAST` on this
  machine, with high contrast off. It was not run with it on.
- **macOS.** Cocoa windows arrive with M11, and increased contrast there is not read.
- **A look's knob arc and slider track** in high contrast are held by the unlit colour's rule, 1.2:1
  from the panel at least (§9), and are not outlined. Their range was not measured on pixels.

## 16. Every system as a person's choice, standing on its scenery

On 2026-10-07 the owner asked for every one of Keel's visual styles - Toy, Art Brut and the rest -
to be selectable as the visual style of eight plug-ins: A Moment In Time, Bad Memory, Beef Up Down
Low, COLLISION, Spectral Scrambler, UnReal Reverb, Velocity Magnet and Virtual Theremin. Keel had
the systems (§7) and a person's choice of appearance (§11), but nothing put the one in the other, and
a system's scenery was drawn only on the showcase's cards.

**What a product writes.** Three lines in its editor's `build()`:

```cpp
appearance().offer(visualSystemChoices({"collision", "COLLISION", own}));  // before the tree is built
root.setGround(true);                                                       // the root panel it builds in
header.emplace<AppearancePicker>(appearance(), "Style");                   // wherever it fits
```

- **`visualSystemChoices(own)`** (keel/ui/bind/appearance.hpp) puts the product's own look first,
  as the default. Then come the seventeen designed systems, Bright Studio to Surreal, each kept by
  its id (`visual::systemId`: "toy", "brut") and named as the system is. Last comes "High contrast",
  the product's own look made so (§11), marked for the times Windows asks for it (§15). Classic Dark
  is not offered: the product's own look stands in its place.
- **The product's own tokens go with it.** A product paints parts of its own with tokens of its own:
  a section's tint, a spectrogram's colours, a look registered for one control. Each system's theme
  takes every token of the product's that it lacks and Keel does not know by name
  (`Theme::fillFrom` through `visual::isKeelToken`), so nothing the product paints falls back to
  magenta. Those tokens keep the product's colours in every system. A product that wants one to
  follow each system sets it on the returned choices before it offers them.
- **Keel's own tokens stay the system's**, even those it leaves to a fallback: every token theme JSON
  writes, from the framework's colours to a look's inks, parts and metrics. Until 2026-10-13 they
  went with the product's too. Beef Up Down Low's theme tunes ten look inks for its own look, and
  its near-black well and key faces landed in the systems that leave those inks to fall back to
  their own colours. Art Brut's picker and entry field and Surreal's preset buttons became dark words
  on dark faces, which its test caught in 24 of 68 places. A product that wants one of Keel's
  tokens in every system sets it on the returned choices in the same way.
- **The choice is the person's**, kept in `Interface.json` by id, as every appearance is (§11).
  Every open editor of the product takes it up, and a preset never holds it.
- **The ground.** `Panel::setGround(true)` marks the panel an editor is built in as its ground: the
  window everything stands on. A theme names the look that paints grounds on `"look.ground"`
  (`LookPart::Ground`). Every system but Classic names `"keel.scenery"`
  (`visual::kSceneryLook`), Keel's second built-in look. It paints the scenery of the system
  `"look.ground.scenery"` names, the same scenery as the showcase's, then lays a veil over it:
  `"color.look.veil"` at `"metric.look.veil"`. With no look named for grounds - Keel's own themes,
  Classic, any product's theme, high contrast - a ground is painted as any other panel, so a product
  that marks its root and offers nothing looks exactly as it did.
- **Only the look named for grounds paints one.** A look on `"look.all"` is not asked, and neither is
  an element's own look: either may predate grounds and answer for every family it is handed. Both
  resolvers keep the rule, the widgets' and core's.
- **High contrast takes the scenery away**, however veiled: what cannot be read flat goes (§11).
- **Theme JSON carries all four tokens**, so a system copied into a product as a file stands on the
  same ground.

### Words on the ground

The showcase puts every word on a panel. A product puts words straight on its ground: its title,
the preset bar's name, a status line. Controls stand on it too. So every system's ground is held to
WCAG AA on its pixels: text and secondary text at 4.5:1, and the lit colour at 3:1. The figure is the
least that any of the four kinds of eyes sees (§13), on every pixel the ground is rendered in at five
sizes: 480x320, 900x600 and 1500x950 dips at 100 %, and 640x420 and 1280x800 at 200 %
(`ui_words_read_on_every_system_s_ground`).

Ten systems' scenery holds the rule bare. On the other seven, a veil lies over it, as little as holds.
The test renders each scenery bare as well and finds the least veil that would hold, to a hundredth.
It fails if a system's veil falls short, and fails as well if the veil is more than 0.05 beyond that
least. Each veil is that least plus 0.03, the margin for a renderer that lands a step of 8-bit colour
elsewhere. Each veil's colour is the system's own, or one step from it where its own cannot hold.

| System | Veil | Bare: text, secondary, lit | On the ground: text, secondary, lit |
|---|---|---|---|
| Bright Studio | none | 14.36, 4.78, 3.34 | the same |
| Neon | none | 13.53, 5.53, 3.83 | the same |
| Glow in the Dark | none | 15.96, 6.42, 13.40 | the same |
| Ultraviolet | none | 11.56, 4.79, 3.34 | the same |
| Glass | none | 5.78, 4.76, 4.73 | the same |
| Holographic | none | 11.57, 6.66, 3.74 | the same |
| Retro Laboratory | 0.24 of its cream card `#efe7d2` (least 0.21) | 8.00, **4.02**, 3.18 | 9.13, 4.59, 3.62 |
| Retro Digital | 0.21 of its ground `#151618` (least 0.18) | 11.72, 5.75, **2.90** | 12.19, 5.97, 3.01 |
| Industrial | 0.74 of its ground `#1c1d1f` (least 0.71) | **1.33, 1.00, 1.00** | 7.67, 5.03, 5.28 |
| Art Brut | 0.75 of its paper `#efe9dc` (least 0.72) | **2.82, 1.40, 1.00** | 10.54, 5.34, 3.16 |
| Street | 0.34 of darker concrete `#232325` (least 0.31) | 5.28, 4.63, **2.14** | 7.71, 6.77, 3.12 |
| Psychedelic | 0.19 of its violet `#1a0b2e` (least 0.16) | 4.83, **3.64, 2.71** | 6.24, 4.69, 3.49 |
| Bio-Organic | none | 7.59, 4.97, 6.35 | the same |
| Minimal Luxury | none | 14.94, 6.04, 7.68 | the same |
| Toy | 0.45 of a deeper blue `#173670` (least 0.42) | **3.50, 2.89, 2.25** | 5.72, 4.72, 3.67 |
| Blueprint | 0.35 of its blue `#0f3b7a` (least 0.32) | 4.99, **3.63**, 4.99 | 6.28, 4.56, 6.28 |
| Surreal | 0.46 of its milk `#fff6e9` (least 0.43) | 4.72, **3.23, 1.86** | 8.14, 5.57, 3.09 |

What fell short bare, in bold, and why:
- **Industrial**: its hazard bands, yellow under white words. They show through the veil as worn paint.
- **Art Brut**: its red disc and blue slab, under black ink.
- **Toy**: its secondary text stands 3.5:1 even on its plain blue, so no veil of that blue could hold.
  Its veil is a deeper blue.
- **Street**, **Surreal** and **Retro Digital**: the lit colour, on the spray of the same pink, on the
  dusk's violet, and on the grid's lines drawn crisp at 200 %.
- **Retro Laboratory**, **Psychedelic** and **Blueprint**: secondary text, on the printed noise, the
  orange field and the fine grid.

### Found on the way: glows that changed with their size

A scenery's glows were blurred discs (`fillSoftCircle`), each blurred by a sigma of 0.55 of its
radius. A blur's sigma is capped, at 256 dips by the painter and at 128 device pixels by the
renderer (`kMaxBlurPixels`). On a large editor, or any editor at 200 %, a glow blurred past the cap
kept a solid core at its full strength. Glass's ground stood secondary text at 7.24:1 at 480x320 and
at 3.84:1 at 1500x950. The showcase's cards had the same fault at 200 %. A glow is now the radial
gradient that blur makes: the blurred disc's profile, worked out numerically at eight stops out to
2.25 radii (0.449 of its colour's opacity at the centre, 0.305 a quarter of the way out, 0.093
halfway, 0.012 at three quarters). It is the same at every size and scale, and costs a gradient fill
instead of a blur. With its glows as they were designed, Glass needs no veil at all. Every showcase
check still passes: at 100 % and 200 %, high contrast, the explorer, colour vision and the generated
concepts.

### The poly synth

The poly synth offers all of them: Dark, Light, the seventeen systems and High contrast, twenty
choices in its header's picker (`poly_synth_editor_turns_to_high_contrast_while_windows_asks`). Its
root panel is its ground. `keel-ui-demo --poly --appearance toy --screenshot out.png 2` renders it in
any of them.

### What the first products found, and what Keel added for them

The eight products adopted this the same day, each in its own session, and three findings came back.
- **The preset bar folds in the systems** (Spectral Scrambler). The systems set wider type than Keel's
  dark: Minimal Luxury's capitals tracked wide, Toy's and Art Brut's 22 px titles, wider words on every
  button. At Spectral Scrambler's fixed width of 1064 dips, its bar folded to Hidden in all seventeen,
  leaving the five preset buttons and no "..." to find KEEP and the banks. A product checks
  `PresetBar::fold()` in every appearance at the sizes its window opens at.
  - **`Appearance::walk(size, visit)`** puts each choice on the scene in turn, lays it out at `size`
    and calls `visit`. Nothing is kept: no file is written and no other editor follows. Then the
    choice and the size are put back. A product's test of what must hold in every appearance becomes a
    call (COLLISION's suggestion).
  - **The poly synth** keeps the "..." menu in all twenty at its preferred size, measured in each, from
    999 dips wide (Bio-Organic) to 1130 (Minimal Luxury)
    (`poly_synth_editor_keeps_its_preset_bar_whole_in_every_appearance`). At its floor, 640 x 420, the
    bar folds to Hidden in every one of them, Keel's dark included, as it was built to when a header has
    no more room.
- **A product's own tints fall short on pale grounds** (Spectral Scrambler). Its pastel section tints
  stood about 1.5-2:1 on Bright Studio, Holographic, Retro Laboratory, Toy, Street, Blueprint and
  Surreal. **`visual::readableInk(ink, theme, ratio)`** moves a product's own colour toward the theme's
  text, a hundredth of the way at a time and no further than it must, until it stands at the ratio on
  the editor's ground (its background under the veil) and on its panels, for every kind of eyes: 3:1
  for what shows a state or a shape, 4.5:1 for words. In the test, 190 of 190 inks on Keel's two
  themes and the seventeen systems hold, 80 of them moved
  (`ui_a_product_s_own_ink_is_held_readable_on_every_ground`).
- **A knob's title ran into the next knob** (Virtual Theremin). A knob's title keeps the diameter and 16
  more, and in Minimal Luxury, Bright Studio and Toy a long title's capitals ran past it. Fitting titles
  by default would move the layout of every knob whose title is wider than that, in every product, so it
  is asked for: **`Knob::setTitleFits(true)`** gives a title its own width where its words are wider,
  and the default where they are not; a width set with `setTitleWidth` still wins, the value text keeps
  its width, and turning the knob relayouts nothing (`ui_a_knob_s_title_fits_its_words_when_asked`).
- **The accent is not held on panels** (Virtual Theremin). `color.accent` is a system's colour for
  marks, not one held against its panels: Toy's red stands 1.2:1 on its blue, for every kind of eyes.
  What the systems hold at 3:1 on their panels is the look's lit ink,
  `look::effectiveInk(theme, look::ink::kLit)`, which the knobs, sliders and meters draw their values
  in. A product that draws graphics of its own on a panel draws them in that, or passes its colour
  through `readableInk`.
- **A first click in the picker's menu chose another row** (Spectral Scrambler, NOT VERIFIED there). In a
  real window, the first posted click on "Toy" among the nineteen rows, opened upward, chose Art Brut,
  five rows above; five later clicks chose Toy. Not reproduced, and not explained. A menu opens above
  its picker when all its rows fit there, and then does not scroll, so its rows stand where they were
  painted in every opening. Otherwise it covers the editor and scrolls, opening scrolled to show the
  current choice: there a point measured in one opening can be another row in an opening whose current
  choice is another, and Art Brut and Toy are five rows apart, but that is not the placement seen. In
  both placements, sixteen rows brought into view with the wheel and clicked where they were painted
  chose those rows, on the first opening and after each style changed the fonts
  (`ui_appearance_picker_menu_chooses_the_row_painted_under_the_click`).

### Measured

Each figure is from the build's own output on 2026-10-07.
- **The table above**, from `ui_words_read_on_every_system_s_ground`, MSVC Guarded.
- **The ground is the scenery and its veil**, pixel for pixel, in all seventeen systems; a panel that
  is not the ground pays the ground's tokens no heed, also pixel for pixel
  (`ui_every_system_but_classic_stands_on_its_scenery`).
- **A ground records without allocating** once its scratch has grown, in Art Brut (a path drawn by
  hand), Glass and Psychedelic (`ui_a_ground_records_without_allocating_once_warm`).
- **The poly synth in all twenty**, rendered at 200 % through `keel-ui-demo`, and looked at. The
  preset bar reads `<` name `>` Browse Save in every one.
- **In a real window.** The poly synth in `keel-ui-demo`'s window at 200 %, opened in Toy and in Art
  Brut and captured with PrintWindow, matches its offscreen render. The window kept the choice in
  `Interface.json`, in a folder of the run's own, which was removed.
- **`keel new`.** A product scaffolded from the template, which now offers every system and stands on
  its ground, built and passed its editor test; it was removed afterwards.

### Fault injection

Fourteen faults (2026-10-07), one at a time, each built and run against the check meant for it, and
put back byte for byte. Each was caught.

| Fault | Caught by |
|---|---|
| Toy veiled at 0.30, less than holds | the words test |
| Retro Laboratory veiled at 0.40, far more than it needs | the words test: more than 0.05 past the least |
| the glows drawn as a capped blur again | the words test, six systems |
| the veil never laid | the scenery test (the ground is not its scenery and veil) and the words test |
| the ground drawn with a path of its own, allocating | the allocation test |
| an id found by its first three letters | the scenery test: "toy " found Toy |
| a ground panel painted as any panel | the scenery test |
| a look on `"look.all"` asked for the ground | the test of a ground no look paints: a product's look painted it |
| core's resolver asks `"look.all"` for the ground | core's look test |
| high contrast keeps the scenery | the high-contrast test |
| theme JSON forgets which scenery | the JSON test |
| `Theme::fillFrom` writes over what a theme holds | core's theme test |
| the systems offered without the product's tokens | the choices test: the product's tint missing in all seventeen |
| the product's own look offered last | the choices test |

Eight more for what the first products found, each caught the same way:

| Fault | Caught by |
|---|---|
| a product's ink held one hundredth of the way short | the ink test |
| a product's ink held on the ground alone, not on the panels | the ink test |
| the walk leaves its last choice on | the walk test |
| the walk lays out at the size the scene had | the walk test |
| a menu hit-tests its rows as if unscrolled | the menu test: a click on a scrolled row chose another |
| a menu opens without showing the current choice | the menu test, once the first opening began with a choice far down the list; before that change it could not have failed |
| the poly synth asks only for its preset buttons' room | the poly synth's test: Hidden in all twenty |
| a knob ignores being asked to fit its title | the knob title test: the long title kept 56 dips |

Five more for Beef Up Down Low's finding (2026-10-13), that every system took the product's tuning of
Keel's own tokens, each caught the same way:

| Fault | Caught by |
|---|---|
| the whole theme offered, as before | the choices test: a system's theme JSON is no longer the system's, in every system that leaves one of the product's Keel tokens to a fallback - all but Retro Laboratory, which sets them all |
| a colour's name taken for Keel's without its section | the Keel tokens test (24 checks) and the choices test |
| a filtered fill carries everything | core's theme test |
| one ink left out of the names | the Keel tokens test (4 checks) |
| every token taken for Keel's | the Keel tokens test, and the choices test: the product's tint missing |

### NOT VERIFIED

- **The products.** Each of the eight plug-ins adopts this in its own session, and checks its own
  editor in every system: its own painting, its own tokens, and whether its layout holds each
  system's type and proportions. None had adopted it when this landed.
- **A style chosen in an open editor keeps the window** (not built; UnReal Reverb found it). The
  choice lays out at the window's size, and nothing asks the host for more room: the adapters take
  their limits from the preferred size when the window opens. A style whose preferred size is larger
  is squeezed until the editor reopens. Until the adapters renegotiate (docs/CAPABILITY_BACKLOG.md), a
  product lays out for its widest style, found with `Appearance::walk`.
- **Switching by hand in a real window.** The picker's choice is tested through the dropdown and
  through `Appearance::choose`, and every system was rendered and two opened in a window. Nobody
  clicked through the picker's twenty rows in a window.
- **The GPU's pixels against the software renderer's.** The words test reads the software
  renderer's pixels. The real window, drawn by Direct3D, matched by eye in Toy and Art Brut and was
  not compared pixel by pixel. The 0.03 spare in each veil is there for a renderer that lands a step
  elsewhere.
- **A ground's cost per frame.** A meter that animates repaints the ground under it every frame: a
  few fills and gradients, clipped to the damage, and no allocation. It was not timed.
- **Hosts and macOS.** No host was opened, and Cocoa windows arrive with M11.
