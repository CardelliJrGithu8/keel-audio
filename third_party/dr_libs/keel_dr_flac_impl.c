/* Keel's implementation translation unit for the vendored dr_flac header (docs/DEPENDENCIES.md).
 * Compiled with the library's own expectations, never with Keel's warning set; keel_audiofile
 * links the resulting library PRIVATE and only ever includes the declarations.
 *
 * No stdio: Keel reads the file itself, so the decoder only ever sees a span of bytes it cannot
 * outlive. No Ogg: a FLAC stream inside an Ogg container is a second container Keel does not
 * claim to read, and leaving it out is that much less code reachable from untrusted input. */

#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#define DR_FLAC_NO_OGG
#include "dr_flac.h"
