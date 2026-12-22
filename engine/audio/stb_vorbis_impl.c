/* stb_vorbis (public domain / MIT, Sean Barrett), pinned in cmake/deps.cmake. Only the
   in-memory API is used: no stdio file access from the decoder. */
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#include "stb_vorbis.c"
