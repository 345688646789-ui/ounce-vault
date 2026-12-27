// Minimal stub so SeedSwap engine compiles without SeedSwap's UI/GFX layer.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t *px;
    int w, h;
} Image;

static inline bool img_decode_jpeg(const uint8_t *data, int len, Image *out) {
    (void)data; (void)len;
    if (out) { out->px = NULL; out->w = 0; out->h = 0; }
    return false;
}
static inline void img_scale(const Image *src, int w, int h, Image *dst) {
    (void)src; (void)w; (void)h;
    if (dst) { dst->px = NULL; dst->w = 0; dst->h = 0; }
}
static inline void img_free(Image *im) {
    if (im) { im->px = NULL; im->w = 0; im->h = 0; }
}
