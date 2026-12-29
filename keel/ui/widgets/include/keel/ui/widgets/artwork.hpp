#pragma once

#include <keel/ui/core/look.hpp>

// Optional bitmap materials, with native geometry and normal widget behaviour. Load/decode on the
// control thread, put the pixels in Scene::images(), and register these looks with Scene::addLook.
// A look owns only an id: it never borrows a scene, renderer or pixel buffer. See docs/ARTWORK.md.

namespace keel::ui::artwork {

/// Zero disables bitmap artwork without changing look names. visual::highContrast sets it to zero.
inline constexpr ThemeKey kEnabled = themeKey("metric.artwork.enabled");
/// Decorative picture strength, multiplied by the panel or button style's opacity.
inline constexpr ThemeKey kStrength = themeKey("metric.artwork.strength");

struct Image {
    ImageId id = kNoImage;
    /// Normalized source crop, not pixels: updates with a different resolution keep the same crop.
    /// Must lie inside [0,1]^2. Use a square crop for a round knob's body.
    Rect crop{0.0f, 0.0f, 1.0f, 1.0f};
};

enum class Indicator : std::uint8_t { Line, Dot };
struct KnobStyle {
    float bodyRatio = 0.74f; ///< body diameter / face diameter, clamped to 0.35..0.85
    Indicator indicator = Indicator::Line;
};

/// Static lit material cap, native origin/value arc and a two-tone pointer readable on light and
/// dark artwork. Never rotates the bitmap: the illumination remains fixed while the pointer moves.
/// Missing, released, invalid-crop or refused pictures use a vector body with the same indicator.
/// Focus, text, input, parameter gestures and semantics remain the owning Knob's.
class KnobLook final : public Look {
public:
    explicit KnobLook(Image image, KnobStyle style = {}) noexcept : image_(image), style_(style) {}
    [[nodiscard]] bool paints(LookPart part) const noexcept override { return part == LookPart::Knob; }
    void paint(Painter&, LookPart, const Rect&, const LookState&, const Theme&, LookScratch&) const override;

private:
    Image image_;
    KnobStyle style_;
};

struct SliderStyle {
    float thumbLength = 12.0f; ///< along travel, bounded to 2..14 DIP and both endpoint clearances
    float thumbWidth = 20.0f;  ///< across travel, bounded to 2..48 DIP and the control's size
};

/// A material thumb over a native rail, origin notch and bipolar value fill. Travel uses Slider's
/// 7 DIP track start and minimum 1 DIP travel; the thumb shrinks at tight endpoint margins.
/// The bitmap's lighting stays fixed on either axis. Input, gestures, focus and semantics remain
/// the owning Slider's. Missing, invalid or refused artwork leaves the same native cues. Faces
/// shorter than 14 DIP along travel draw a bounded vector stub without a material thumb.
class SliderLook final : public Look {
public:
    explicit SliderLook(Image image, SliderStyle style = {}) noexcept : image_(image), style_(style) {}
    [[nodiscard]] bool paints(LookPart part) const noexcept override { return part == LookPart::Slider; }
    void paint(Painter&, LookPart, const Rect&, const LookState&, const Theme&, LookScratch&) const override;

private:
    Image image_;
    SliderStyle style_;
};

struct ToggleStyle {
    float thumbRatio = 0.90f; ///< material thumb / native thumb diameter, bounded to 0.5..1
};

/// A material thumb on a native on/off track. Checked state changes the track immediately while
/// LookState::value follows the owning Toggle's existing thumb animation. No bitmap contains a
/// state or caption; native position and two-tone markings remain readable on light or dark art.
/// The normal Toggle retains its fixed switch geometry, label, focus, events and semantics.
class ToggleLook final : public Look {
public:
    explicit ToggleLook(Image image, ToggleStyle style = {}) noexcept : image_(image), style_(style) {}
    [[nodiscard]] bool paints(LookPart part) const noexcept override { return part == LookPart::Toggle; }
    void paint(Painter&, LookPart, const Rect&, const LookState&, const Theme&, LookScratch&) const override;

private:
    Image image_;
    ToggleStyle style_;
};

struct ButtonStyle {
    float opacity = 0.18f; ///< bounded to 0..0.25; decoration behind the native caption
    float padding = 4.0f;  ///< material inset, at least the native corner radius
};

/// A decorative material well inside a native rounded button face. Vector underlay, hover/press
/// overlays and disabled cues remain visible when artwork is absent or refused. The bitmap stays
/// stationary; the owning Button retains its caption, focus overlay, sizing, input and semantics.
/// Subtle artwork is not a contrast guarantee for arbitrary pictures or custom themes.
/// Threads: Control/UI only; not realtime.
class ButtonLook final : public Look {
public:
    explicit ButtonLook(Image image, ButtonStyle style = {}) noexcept : image_(image), style_(style) {}
    [[nodiscard]] bool paints(LookPart part) const noexcept override { return part == LookPart::Button; }
    void paint(Painter&, LookPart, const Rect&, const LookState&, const Theme&, LookScratch&) const override;

private:
    Image image_;
    ButtonStyle style_;
};

struct PanelStyle {
    float opacity = 0.18f; ///< bounded to 0..1, decoration only
    float padding = 8.0f;  ///< material is inset inside the native frame and away from round corners
};

/// A framed material well: rounded native frame, inset rectangular artwork fitted by center crop,
/// and a native border. Text and controls belong to the normal Panel. No claim of arbitrary text
/// contrast over a photograph: keep texture subtle and use opaque label/control surfaces as needed.
class PanelLook final : public Look {
public:
    explicit PanelLook(Image image, PanelStyle style = {}) noexcept : image_(image), style_(style) {}
    [[nodiscard]] bool paints(LookPart part) const noexcept override { return part == LookPart::Panel; }
    void paint(Painter&, LookPart, const Rect&, const LookState&, const Theme&, LookScratch&) const override;

private:
    Image image_;
    PanelStyle style_;
};

/// Aspect-preserving source crop to fill a destination (both finite and nonempty). Empty on bad
/// geometry. Useful for waveform thumbnails, panel art and other editor design objects.
[[nodiscard]] Rect coverCrop(const Rect& source, Size destination) noexcept;

} // namespace keel::ui::artwork
