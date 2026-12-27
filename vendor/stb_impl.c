/* Single compilation unit for vendored stb libraries (MIT / Public Domain). */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#include "stb_image.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

// STB_TRUETYPE_IMPLEMENTATION is provided by source/ov_gfx.c
// #include "stb_truetype.h"
