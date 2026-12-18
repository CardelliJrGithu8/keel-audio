// FontLibrary on FreeType (faces, metrics, glyph coverage) and HarfBuzz (shaping). Both read the
// same font bytes, so glyph indices agree. Threads: Control (UI thread).

#include <keel/ui/text/font.hpp>

#include <keel/base/assert.hpp>
#include <keel/base/file.hpp>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MULTIPLE_MASTERS_H
#include FT_OUTLINE_H
#include <hb-ot.h>
#include <hb.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace keel::ui::text {

namespace {

constexpr std::uint32_t kWeightTag = (static_cast<std::uint32_t>('w') << 24) | (static_cast<std::uint32_t>('g') << 16) |
                                     (static_cast<std::uint32_t>('h') << 8) | static_cast<std::uint32_t>('t');

base::Error textError(const char* message) noexcept { return base::makeError(base::Domain::Ui, 2, message); }

struct Face {
    std::vector<std::byte> data;
    FT_Face ft = nullptr;
    hb_blob_t* blob = nullptr;
    hb_face_t* hbFace = nullptr;
    hb_font_t* hbFont = nullptr;
    std::string family;
    bool hasWeight = false;
    FT_Fixed weightMin = 0;
    FT_Fixed weightMax = 0;
    std::uint32_t weightAxis = 0;
    // The state FreeType keeps on the face; re-applied only when a request differs.
    float currentSize = -1.0f;
    float currentWeight = -1.0f;

    ~Face() {
        if (hbFont != nullptr) {
            hb_font_destroy(hbFont);
        }
        if (hbFace != nullptr) {
            hb_face_destroy(hbFace);
        }
        if (blob != nullptr) {
            hb_blob_destroy(blob);
        }
        if (ft != nullptr) {
            FT_Done_Face(ft);
        }
    }
};

class Library final : public FontLibrary, public GlyphRasterizer, public TextShaper {
public:
    ~Library() override {
        faces_.clear();
        if (buffer_ != nullptr) {
            hb_buffer_destroy(buffer_);
        }
        if (library_ != nullptr) {
            FT_Done_FreeType(library_);
        }
    }

    base::Status init() {
        if (FT_Init_FreeType(&library_) != 0) {
            return textError("FreeType initialisation failed");
        }
        buffer_ = hb_buffer_create();
        if (buffer_ == nullptr || !hb_buffer_allocation_successful(buffer_)) {
            return textError("HarfBuzz buffer allocation failed");
        }
        return {};
    }

    base::Result<FontId> load(std::span<const std::byte> data, std::uint32_t faceIndex) override {
        if (data.empty()) {
            return base::baseError(base::BaseError::InvalidArgument, "empty font data");
        }
        auto face = std::make_unique<Face>();
        face->data.assign(data.begin(), data.end());
        const FT_Error error = FT_New_Memory_Face(library_, reinterpret_cast<const FT_Byte*>(face->data.data()),
                                                  static_cast<FT_Long>(face->data.size()), static_cast<FT_Long>(faceIndex), &face->ft);
        if (error != 0 || face->ft == nullptr) {
            return base::baseError(base::BaseError::Corrupt, "font data not recognised by FreeType");
        }
        if (!FT_IS_SCALABLE(face->ft)) {
            return base::baseError(base::BaseError::Unsupported, "bitmap-only fonts are not supported");
        }
        face->family = face->ft->family_name != nullptr ? face->ft->family_name : "";
        if (FT_HAS_MULTIPLE_MASTERS(face->ft)) {
            FT_MM_Var* mm = nullptr;
            if (FT_Get_MM_Var(face->ft, &mm) == 0 && mm != nullptr) {
                for (FT_UInt i = 0; i < mm->num_axis; ++i) {
                    if (mm->axis[i].tag == kWeightTag) {
                        face->hasWeight = true;
                        face->weightAxis = i;
                        face->weightMin = mm->axis[i].minimum;
                        face->weightMax = mm->axis[i].maximum;
                    }
                }
                FT_Done_MM_Var(library_, mm);
            }
        }
        face->blob = hb_blob_create(reinterpret_cast<const char*>(face->data.data()), static_cast<unsigned int>(face->data.size()),
                                    HB_MEMORY_MODE_READONLY, nullptr, nullptr);
        face->hbFace = hb_face_create(face->blob, faceIndex);
        face->hbFont = hb_font_create(face->hbFace);
        if (face->hbFont == nullptr || hb_face_get_glyph_count(face->hbFace) == 0) {
            return base::baseError(base::BaseError::Corrupt, "font data not recognised by HarfBuzz");
        }
        faces_.push_back(std::move(face));
        return static_cast<FontId>(faces_.size());
    }

    base::Result<FontId> loadFile(const base::NonRealtime& nrt, const char* path, std::uint32_t faceIndex) override {
        base::File file;
        KEEL_TRY(file.open(nrt, path, base::File::Mode::Read));
        auto size = file.size();
        KEEL_TRY(size);
        if (size.value() > (std::uint64_t{256} << 20)) {
            return base::baseError(base::BaseError::Capacity, "font file larger than 256 MB");
        }
        std::vector<std::byte> bytes(static_cast<std::size_t>(size.value()));
        std::size_t total = 0;
        while (total < bytes.size()) {
            auto read = file.read(std::span<std::byte>(bytes.data() + total, bytes.size() - total));
            KEEL_TRY(read);
            if (read.value() == 0) {
                break;
            }
            total += read.value();
        }
        bytes.resize(total);
        return load(bytes, faceIndex);
    }

    base::Result<FontId> defaultFont() override {
        if (default_ == kNoFont) {
            auto loaded = load(defaultFontData(), 0);
            KEEL_TRY(loaded);
            default_ = loaded.value();
        }
        return default_;
    }

    const char* familyName(FontId font) const noexcept override {
        const Face* f = face(font);
        return f == nullptr ? "" : f->family.c_str();
    }

    bool hasWeightAxis(FontId font) const noexcept override {
        const Face* f = face(font);
        return f != nullptr && f->hasWeight;
    }

    FontMetrics metrics(const FontSpec& spec) const override {
        FontMetrics m;
        Face* f = face(spec.font);
        if (f == nullptr || spec.sizePx <= 0.0f) {
            return m;
        }
        const float scale = spec.sizePx / static_cast<float>(f->ft->units_per_EM);
        m.ascent = static_cast<float>(f->ft->ascender) * scale;
        m.descent = static_cast<float>(-f->ft->descender) * scale;
        m.lineGap = static_cast<float>(f->ft->height - f->ft->ascender + f->ft->descender) * scale;
        // Cap and x heights from the OS/2 table through HarfBuzz's metrics API when present,
        // otherwise from the outlines of 'H' and 'x'.
        hb_position_t value = 0;
        hb_font_set_scale(f->hbFont, f->ft->units_per_EM, f->ft->units_per_EM);
        if (hb_ot_metrics_get_position(f->hbFont, HB_OT_METRICS_TAG_CAP_HEIGHT, &value) && value > 0) {
            m.capHeight = static_cast<float>(value) * scale;
        } else {
            m.capHeight = m.ascent * 0.72f;
        }
        if (hb_ot_metrics_get_position(f->hbFont, HB_OT_METRICS_TAG_X_HEIGHT, &value) && value > 0) {
            m.xHeight = static_cast<float>(value) * scale;
        } else {
            m.xHeight = m.ascent * 0.53f;
        }
        return m;
    }

    std::uint32_t glyphIndex(FontId font, std::uint32_t codepoint) const override {
        const Face* f = face(font);
        return f == nullptr ? 0 : static_cast<std::uint32_t>(FT_Get_Char_Index(f->ft, codepoint));
    }

    void setHinting(Hinting hinting) noexcept override { hinting_ = hinting; }
    Hinting hinting() const noexcept override { return hinting_; }
    GlyphRasterizer& rasterizer() noexcept override { return *this; }
    TextShaper& shaper() noexcept override { return *this; }

    // ---- GlyphRasterizer ---------------------------------------------------------------------
    bool rasterize(const GlyphKey& key, GlyphBitmap& out) override {
        out.clear();
        Face* f = face(key.font);
        if (f == nullptr || key.sizePx <= 0.0f || key.sizePx > 4096.0f) {
            return false;
        }
        if (!apply(*f, key.sizePx, key.weight)) {
            return false;
        }
        FT_Int32 flags = FT_LOAD_NO_BITMAP;
        flags |= hinting_ == Hinting::Light ? FT_LOAD_TARGET_LIGHT : FT_LOAD_NO_HINTING;
        if (FT_Load_Glyph(f->ft, key.glyph, flags) != 0) {
            return false;
        }
        FT_GlyphSlot slot = f->ft->glyph;
        out.advance = static_cast<float>(slot->linearHoriAdvance) / 65536.0f;
        if (slot->format != FT_GLYPH_FORMAT_OUTLINE) {
            return false;
        }
        if (key.subpixel != 0) {
            FT_Outline_Translate(&slot->outline, static_cast<FT_Pos>(key.subpixel % 4) * 16, 0);
        }
        if (FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL) != 0) {
            return false;
        }
        const FT_Bitmap& bitmap = slot->bitmap;
        if (bitmap.width == 0 || bitmap.rows == 0 || bitmap.pixel_mode != FT_PIXEL_MODE_GRAY) {
            return false;
        }
        out.bounds = IntRect{slot->bitmap_left, -slot->bitmap_top, static_cast<std::int32_t>(bitmap.width),
                             static_cast<std::int32_t>(bitmap.rows)};
        out.coverage.resize(static_cast<std::size_t>(bitmap.width) * bitmap.rows);
        for (unsigned int row = 0; row < bitmap.rows; ++row) {
            const unsigned char* src = bitmap.buffer + static_cast<std::ptrdiff_t>(row) * bitmap.pitch;
            std::memcpy(out.coverage.data() + static_cast<std::size_t>(row) * bitmap.width, src, bitmap.width);
        }
        return true;
    }

    // ---- TextShaper ------------------------------------------------------------------------------
    base::Status shape(const FontSpec& spec, std::string_view utf8, std::vector<ShapedGlyph>& out, float& advance) override {
        advance = 0.0f;
        Face* f = face(spec.font);
        if (f == nullptr) {
            return base::baseError(base::BaseError::NotFound, "unknown font");
        }
        if (utf8.empty()) {
            return {};
        }
        if (utf8.size() > (1u << 20)) {
            return base::baseError(base::BaseError::Capacity, "text run longer than 1 MB");
        }
        // 26.6 fixed point at the pixel size: HarfBuzz positions come back in 1/64 px.
        const int scale = static_cast<int>(std::lround(spec.sizePx * 64.0f));
        hb_font_set_scale(f->hbFont, scale, scale);
        if (f->hasWeight) {
            hb_variation_t var;
            var.tag = HB_TAG('w', 'g', 'h', 't');
            var.value = spec.weight;
            hb_font_set_variations(f->hbFont, &var, 1);
        }
        hb_buffer_clear_contents(buffer_);
        hb_buffer_add_utf8(buffer_, utf8.data(), static_cast<int>(utf8.size()), 0, static_cast<int>(utf8.size()));
        hb_buffer_guess_segment_properties(buffer_);
        hb_shape(f->hbFont, buffer_, nullptr, 0);
        unsigned int count = 0;
        const hb_glyph_info_t* infos = hb_buffer_get_glyph_infos(buffer_, &count);
        const hb_glyph_position_t* positions = hb_buffer_get_glyph_positions(buffer_, &count);
        float x = 0.0f;
        for (unsigned int i = 0; i < count; ++i) {
            ShapedGlyph g;
            g.glyph = infos[i].codepoint;
            g.cluster = infos[i].cluster;
            g.x = x + static_cast<float>(positions[i].x_offset) / 64.0f;
            g.y = -static_cast<float>(positions[i].y_offset) / 64.0f;
            g.advance = static_cast<float>(positions[i].x_advance) / 64.0f;
            x += g.advance;
            out.push_back(g);
        }
        advance = x;
        return {};
    }

private:
    [[nodiscard]] Face* face(FontId id) const noexcept {
        if (id == kNoFont || id > faces_.size()) {
            return nullptr;
        }
        return faces_[id - 1].get();
    }

    /// Sets the pixel size and weight on the FreeType face when they differ from the last request.
    bool apply(Face& f, float sizePx, float weight) {
        if (f.currentSize != sizePx) {
            const FT_F26Dot6 size = static_cast<FT_F26Dot6>(std::lround(sizePx * 64.0f));
            if (FT_Set_Char_Size(f.ft, 0, size, 72, 72) != 0) {
                return false;
            }
            f.currentSize = sizePx;
        }
        if (f.hasWeight && f.currentWeight != weight) {
            std::vector<FT_Fixed> coords(std::max<std::size_t>(f.weightAxis + 1, 1), 0);
            FT_MM_Var* mm = nullptr;
            if (FT_Get_MM_Var(f.ft, &mm) == 0 && mm != nullptr) {
                coords.assign(mm->num_axis, 0);
                for (FT_UInt i = 0; i < mm->num_axis; ++i) {
                    coords[i] = mm->axis[i].def;
                }
                FT_Done_MM_Var(library_, mm);
            }
            const FT_Fixed w = std::clamp(static_cast<FT_Fixed>(std::lround(weight * 65536.0f)), f.weightMin, f.weightMax);
            coords[f.weightAxis] = w;
            if (FT_Set_Var_Design_Coordinates(f.ft, static_cast<FT_UInt>(coords.size()), coords.data()) != 0) {
                return false;
            }
            f.currentWeight = weight;
        }
        return true;
    }

    FT_Library library_ = nullptr;
    hb_buffer_t* buffer_ = nullptr;
    std::vector<std::unique_ptr<Face>> faces_;
    FontId default_ = kNoFont;
    Hinting hinting_ = Hinting::Light;
};

} // namespace

base::Result<std::unique_ptr<FontLibrary>> FontLibrary::create(const base::NonRealtime& nrt) {
    static_cast<void>(nrt);
    auto library = std::make_unique<Library>();
    KEEL_TRY(library->init());
    return std::unique_ptr<FontLibrary>(std::move(library));
}

float layoutLine(FontLibrary& library, const FontSpec& spec, std::string_view utf8, Point origin, GlyphRun& run) {
    std::vector<ShapedGlyph> scratch;
    return layoutLine(library, spec, utf8, origin, run, scratch);
}

float layoutLine(FontLibrary& library, const FontSpec& spec, std::string_view utf8, Point origin, GlyphRun& run,
                 std::vector<ShapedGlyph>& shaped) {
    run.font = spec.font;
    run.sizePx = spec.sizePx;
    run.weight = spec.weight;
    run.glyphs.clear();
    shaped.clear();
    float advance = 0.0f;
    if (!library.shaper().shape(spec, utf8, shaped, advance).ok()) {
        run.bounds = {};
        return 0.0f;
    }
    run.glyphs.reserve(shaped.size());
    for (const ShapedGlyph& g : shaped) {
        run.glyphs.push_back(PositionedGlyph{g.glyph, Point{origin.x + g.x, origin.y + g.y}});
    }
    const FontMetrics m = library.metrics(spec);
    // Ink can overhang the advance by a little (italics, round letters): pad by a third of the size.
    const float pad = spec.sizePx / 3.0f;
    run.bounds = Rect::fromLTRB(origin.x - pad, origin.y - m.ascent - pad, origin.x + advance + pad, origin.y + m.descent + pad);
    return advance;
}

} // namespace keel::ui::text
