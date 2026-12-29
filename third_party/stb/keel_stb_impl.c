/* Keel's implementation translation unit for the vendored stb headers (docs/DEPENDENCIES.md).
 * Compiled with the library's own expectations, never with Keel's warning set; keel_image links
 * the resulting library PRIVATE and only ever includes the declarations. */

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_PIC
#define STBI_NO_LINEAR
#define STBI_NO_FAILURE_STRINGS
#define STBI_MAX_DIMENSIONS (1 << 15)
#include "stb_image.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"
