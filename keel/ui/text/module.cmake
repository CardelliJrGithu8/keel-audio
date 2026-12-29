keel_add_module(ui/text DEPENDS base ui/paint)

# FreeType and HarfBuzz are implementation details behind FontLibrary, GlyphRasterizer and
# TextShaper (docs/adr/0011, docs/DEPENDENCIES.md): PRIVATE, never in a public header. The
# embedded Inter face is the default font.
target_link_libraries(keel_ui_text PRIVATE keel::freetype keel::harfbuzz keel::inter_font)
