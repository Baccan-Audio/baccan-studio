/* Single-translation-unit implementations of the third-party audio decoders (M16).
 * Kept out of the project targets so -Wall -Wextra -Werror does not apply to them. */
#define DR_MP3_IMPLEMENTATION
#include "dr_mp3.h"

#define DR_FLAC_IMPLEMENTATION
#include "dr_flac.h"

#define STB_VORBIS_NO_PUSHDATA_API
#include "stb_vorbis.c"
