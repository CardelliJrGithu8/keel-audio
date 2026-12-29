#include <keel/ui/widgets/meter.hpp>

#include "widget_paint.hpp"

#include <keel/ui/core/layout.hpp>
#include <keel/ui/core/scene.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace keel::ui {

namespace {

float toDb(float amplitude) noexcept {
    return 20.0f * std::log10(std::max(amplitude, 1.0e-6f));
}

} // namespace

Meter::Meter(std::uint32_t channels, bool vertical) : channels_(std::clamp(channels, 1u, kMaxChannels)), vertical_(vertical) {
    for (std::uint32_t c = 0; c < kMaxChannels; ++c) {
        displayed_[c] = minimumDb_;
        peakDb_[c] = minimumDb_;
    }
}

void Meter::setChannels(std::uint32_t channels) {
    channels_ = std::clamp(channels, 1u, kMaxChannels);
    requestLayout();
}

void Meter::setRange(float minimumDb, float maximumDb) {
    minimumDb_ = std::min(minimumDb, maximumDb - 1.0f);
    maximumDb_ = maximumDb;
    for (std::uint32_t c = 0; c < kMaxChannels; ++c) {
        displayed_[c] = std::max(displayed_[c], minimumDb_);
        peakDb_[c] = std::max(peakDb_[c], minimumDb_);
    }
    requestPaint();
}

void Meter::setLevels(std::span<const float> peaks) {
    const double now = scene() != nullptr ? scene()->time() : lastTick_;
    bool changed = false;
    for (std::uint32_t c = 0; c < channels_ && c < peaks.size(); ++c) {
        const float db = std::clamp(toDb(peaks[c]), minimumDb_, maximumDb_);
        if (db > displayed_[c]) {
            displayed_[c] = db;
            changed = true;
        }
        if (db >= peakDb_[c]) {
            peakDb_[c] = db;
            peakTime_[c] = now;
            changed = true;
        }
    }
    if (changed) {
        requestPaint();
        setAnimating(true);
    }
}

void Meter::tick(double now, double dt) {
    lastTick_ = now;
    bool active = false;
    const float fall = decay_ * static_cast<float>(dt);
    for (std::uint32_t c = 0; c < channels_; ++c) {
        if (displayed_[c] > minimumDb_) {
            displayed_[c] = std::max(displayed_[c] - fall, minimumDb_);
            active = true;
        }
        if (peakDb_[c] > minimumDb_ && now - peakTime_[c] > peakHold_) {
            peakDb_[c] = std::max(peakDb_[c] - fall, minimumDb_);
            active = true;
        } else if (peakDb_[c] > minimumDb_) {
            active = true;
        }
    }
    requestPaint();
    if (!active) {
        setAnimating(false);
    }
}

float Meter::fraction(float db) const noexcept {
    return std::clamp((db - minimumDb_) / (maximumDb_ - minimumDb_), 0.0f, 1.0f);
}

Size Meter::measure(const BoxConstraints& constraints) {
    const float across = static_cast<float>(channels_) * 10.0f + static_cast<float>(channels_ - 1) * 2.0f;
    return layout::applySizeStyle(layout(), vertical_ ? Size{across, 100.0f} : Size{100.0f, across}, constraints);
}

void Meter::paint(Painter& painter) {
    const Theme& t = theme();
    const Rect box = contentBounds();
    std::array<float, kMaxChannels> levels{};
    std::array<float, kMaxChannels> peaks{};
    for (std::uint32_t c = 0; c < channels_; ++c) {
        levels[c] = fraction(displayed_[c]);
        peaks[c] = fraction(peakDb_[c]);
    }
    LookState look;
    look.levels = std::span<const float>(levels.data(), channels_);
    look.peaks = std::span<const float>(peaks.data(), channels_);
    look.over = fraction(-0.5f);
    look.vertical = vertical_;
    look.enabled = enabled();
    look.seed = detail::lookSeed(id(), size());
    if (detail::paintLook(*this, painter, LookPart::Meter, box, look, lookScratch_)) {
        return;
    }
    const float gap = 2.0f;
    const float n = static_cast<float>(channels_);
    const float thickness = ((vertical_ ? box.width : box.height) - gap * (n - 1.0f)) / n;
    const Color low = t.color(theme::kColorMeterLow);
    const Color high = t.color(theme::kColorMeterHigh);
    const Color peakColor = t.color(theme::kColorMeterPeak);
    const Color track = t.color(theme::kColorTrack);
    const float depth = detail::depthOf(t);
    // A meter's range is outlined when the theme asks for it, as a knob's and a slider's tracks are:
    // high contrast makes the empty part a ground as deep as the panel, and only the level showed.
    const float outline = t.metric(theme::kMetricTrackOutline, 0.0f);
    for (std::uint32_t c = 0; c < channels_; ++c) {
        const float offset = static_cast<float>(c) * (thickness + gap);
        const Rect bar = vertical_ ? Rect{box.x + offset, box.y, thickness, box.height} : Rect{box.x, box.y + offset, box.width, thickness};
        painter.fillRoundedRect({bar, 2.0f}, track);
        detail::insetShading(painter, t, bar, Corners::uniform(2.0f), depth); // a trough, with depth
        const float level = fraction(displayed_[c]);
        if (level > 0.0f) {
            Rect fill = bar;
            if (vertical_) {
                fill.height = bar.height * level;
                fill.y = bar.bottom() - fill.height;
            } else {
                fill.width = bar.width * level;
            }
            const Paint gradient = vertical_ ? Paint::linear({bar.x, bar.bottom()}, {bar.x, bar.y}, {{0.0f, low}, {0.75f, low}, {1.0f, high}})
                                             : Paint::linear({bar.x, bar.y}, {bar.right(), bar.y}, {{0.0f, low}, {0.75f, low}, {1.0f, high}});
            painter.fillRoundedRect({fill, 2.0f}, gradient);
        }
        if (outline > 0.0f && std::min(bar.width, bar.height) > 2.0f * outline) {
            // Inside the bar and over the level's edge, so the gap between two channels stays the
            // panel's and nothing is drawn outside the meter.
            StrokeStyle edge;
            edge.width = outline;
            painter.strokeRoundedRect({bar.inset(outline * 0.5f, outline * 0.5f), std::max(2.0f - outline * 0.5f, 0.0f)}, edge,
                                      t.color(theme::kColorBorder));
        }
        const float peak = fraction(peakDb_[c]);
        if (peak > 0.0f) {
            const Color color = peakDb_[c] >= -0.5f ? peakColor : t.color(theme::kColorText);
            if (vertical_) {
                const float y = bar.bottom() - bar.height * peak;
                painter.fillRect({bar.x, y - 1.0f, bar.width, 2.0f}, color);
            } else {
                const float x = bar.x + bar.width * peak;
                painter.fillRect({x - 1.0f, bar.y, 2.0f, bar.height}, color);
            }
        }
    }
}

void Meter::describe(SemanticNode& node) const {
    node.role = SemanticRole::Meter;
    // Named by whoever placed it: a meter cannot know whether it shows the output, a sidechain or
    // one band of something.
    char text[32];
    std::snprintf(text, sizeof(text), "%.1f dB", static_cast<double>(displayed_[0]));
    node.value = text;
    node.hasRange = true;
    node.minimum = minimumDb_;
    node.maximum = maximumDb_;
    node.current = displayed_[0];
}

} // namespace keel::ui
