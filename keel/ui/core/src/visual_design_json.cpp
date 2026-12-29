#include <keel/state/json_codec.hpp>
#include <keel/state/tree.hpp>
#include <keel/ui/core/visual_design.hpp>

#include <cmath>

namespace keel::ui::visual {
namespace {
using Tree = state::Tree;
struct Number {
    const char* name;
    float* value;
};
auto numbers(Design& d) {
    return std::array<Number, 16>{{{"radius", &d.style.geometry.radius},
                                   {"border", &d.style.geometry.border},
                                   {"spacing", &d.style.geometry.spacing},
                                   {"padding", &d.style.geometry.padding},
                                   {"dialStroke", &d.style.geometry.dialStroke},
                                   {"glow", &d.style.lighting.glow},
                                   {"glowRadius", &d.style.lighting.glowRadius},
                                   {"shadow", &d.style.lighting.shadow},
                                   {"highlight", &d.style.lighting.highlight},
                                   {"texture", &d.style.surface.texture},
                                   {"opacity", &d.style.surface.opacity},
                                   {"depth", &d.style.surface.depth},
                                   {"toggleSeconds", &d.style.motion.toggleSeconds},
                                   {"labelSize", &d.style.typography.label.sizePx},
                                   {"valueSize", &d.style.typography.value.sizePx},
                                   {"titleSize", &d.style.typography.title.sizePx}}};
}
bool numeric(const state::Value* v, float& out) {
    if (v == nullptr)
        return false;
    if (const auto* f = v->asDouble())
        out = static_cast<float>(*f);
    else if (const auto* i = v->asInt())
        out = static_cast<float>(*i);
    else
        return false;
    return std::isfinite(out);
}
bool integer(const Tree& t, const char* key, std::int64_t& result, std::int64_t max) {
    const auto* v = t.find(key);
    const auto* i = v == nullptr ? nullptr : v->asInt();
    if (i == nullptr || *i < 0 || *i > max)
        return false;
    result = *i;
    return true;
}
} // namespace
std::string toJson(const Design& design) {
    if (!validate(design).ok())
        return {};
    Design d = design;
    Tree t;
    t.set("version", 1);
    Tree& colors = t.child("palette");
    for (std::size_t i = 0; i < kInkCount; ++i) {
        const Color c = d.palette.inks[i];
        Tree rgba;
        rgba.set("r", c.r);
        rgba.set("g", c.g);
        rgba.set("b", c.b);
        rgba.set("a", c.a);
        colors.set(name(static_cast<Ink>(i)), std::move(rgba));
    }
    Tree& s = t.child("style");
    for (const auto& n : numbers(d))
        s.set(n.name, *n.value);
    s.set("material", static_cast<int>(d.style.surface.material));
    s.set("dial", static_cast<int>(d.style.geometry.dial));
    s.set("motif", static_cast<int>(d.style.surface.motif));
    s.set("reducedMotion", d.style.motion.reduced);
    const auto font = [&](const char* key, const ThemeFont& f) {
        Tree v;
        v.set("weight", f.weight);
        v.set("family", f.family);
        s.set(key, std::move(v));
    };
    font("label", d.style.typography.label);
    font("value", d.style.typography.value);
    font("title", d.style.typography.title);
    return state::json::encode(t, true);
}
base::Result<Design> fromJson(std::string_view json) {
    const auto bad = [] { return base::baseError(base::BaseError::Corrupt, "invalid visual design JSON"); };
    if (json.size() > 65536)
        return bad();
    auto decoded = state::json::decode(json);
    if (!decoded.ok())
        return decoded.error();
    const Tree& t = decoded.value();
    std::int64_t version = 0;
    if (!integer(t, "version", version, 1) || version != 1)
        return bad();
    const Tree* colors = t.findChild("palette");
    const Tree* s = t.findChild("style");
    if (colors == nullptr || s == nullptr)
        return bad();
    Design d = recipe(StylePreset::Studio);
    for (std::size_t i = 0; i < kInkCount; ++i) {
        const Tree* c = colors->findChild(name(static_cast<Ink>(i)));
        auto& ink = d.palette.inks[i];
        if (c == nullptr || !numeric(c->find("r"), ink.r) || !numeric(c->find("g"), ink.g) ||
            !numeric(c->find("b"), ink.b) || !numeric(c->find("a"), ink.a))
            return bad();
    }
    for (auto n : numbers(d))
        if (!numeric(s->find(n.name), *n.value))
            return bad();
    std::int64_t v = 0;
    if (!integer(*s, "material", v, 5))
        return bad();
    d.style.surface.material = static_cast<Material>(v);
    if (!integer(*s, "dial", v, 3))
        return bad();
    d.style.geometry.dial = static_cast<Dial>(v);
    if (!integer(*s, "motif", v, 5))
        return bad();
    d.style.surface.motif = static_cast<Motif>(v);
    const auto* reduced = s->find("reducedMotion");
    if (reduced == nullptr || reduced->asBool() == nullptr)
        return bad();
    d.style.motion.reduced = *reduced->asBool();
    const auto font = [&](const char* key, ThemeFont& f) {
        const Tree* spec = s->findChild(key);
        if (spec == nullptr || !numeric(spec->find("weight"), f.weight))
            return false;
        const auto* value = spec->find("family");
        if (value == nullptr || value->asString() == nullptr)
            return false;
        f.family = *value->asString();
        return true;
    };
    if (!font("label", d.style.typography.label) || !font("value", d.style.typography.value) ||
        !font("title", d.style.typography.title) || !validate(d).ok())
        return bad();
    return d;
}
} // namespace keel::ui::visual
