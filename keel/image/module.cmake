keel_add_module(image DEPENDS base)

# stb_image and stb_image_write are implementation details of the codecs: PRIVATE, so the
# headers never reach a public interface or a consumer (docs/DEPENDENCIES.md).
target_link_libraries(keel_image PRIVATE keel::stb)
