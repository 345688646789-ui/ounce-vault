#pragma once
#include <stdbool.h>
#include <stdint.h>

// Packed RGBA8888 (R in low byte, matches libounce PIXEL_FORMAT_RGBA_8888 & PIL RGBA)
static inline uint32_t ov_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24);
}

static inline uint32_t ov_rgb(uint8_t r, uint8_t g, uint8_t b) {
    return ov_rgba(r, g, b, 255);
}

typedef struct {
    uint32_t *pixels;
    int       width;
    int       height;
    int       stride_px;
} OvCanvas;

typedef enum {
    OV_FONT_REGULAR = 0,
    OV_FONT_BOLD    = 1,
} OvFontWeight;

bool ov_gfx_init(void);
void ov_gfx_shutdown(void);

void ov_fill_rect(OvCanvas *c, int x, int y, int w, int h, uint32_t color);
void ov_fill_vgrad(OvCanvas *c, int x, int y, int w, int h, uint32_t top, uint32_t bot);
void ov_fill_hgrad(OvCanvas *c, int x, int y, int w, int h, uint32_t left, uint32_t right);
void ov_fill_rrect(OvCanvas *c, int x, int y, int w, int h, float r, uint32_t color);
void ov_stroke_rrect(OvCanvas *c, int x, int y, int w, int h, float r, float thickness, uint32_t color);
void ov_fill_rrect_hgrad(OvCanvas *c, int x, int y, int w, int h, float r, uint32_t left, uint32_t right);
void ov_fill_circle(OvCanvas *c, float cx, float cy, float r, uint32_t color);
void ov_draw_glow(OvCanvas *c, float cx, float cy, float rx, float ry, uint32_t color, float max_alpha);

// Text
int  ov_text_width(OvFontWeight weight, float size_px, const char *utf8);
void ov_draw_text(OvCanvas *c, OvFontWeight weight, float size_px, int x, int y, uint32_t color, const char *utf8);
void ov_draw_text_right(OvCanvas *c, OvFontWeight weight, float size_px, int right_x, int y, uint32_t color, const char *utf8);
void ov_draw_text_center(OvCanvas *c, OvFontWeight weight, float size_px, int cx, int y, uint32_t color, const char *utf8);
void ov_draw_text_ellipsis(OvCanvas *c, OvFontWeight weight, float size_px, int x, int y, int max_w, uint32_t color, const char *utf8);

// Vector icons
void ov_icon_vault(OvCanvas *c, int x, int y, int size, uint32_t accent, uint32_t core);
void ov_icon_folder(OvCanvas *c, int x, int y, int size, uint32_t color);
void ov_icon_file(OvCanvas *c, int x, int y, int size, uint32_t color, uint32_t fold_color);
void ov_icon_lock(OvCanvas *c, int x, int y, int size, uint32_t color);
void ov_icon_usb(OvCanvas *c, int x, int y, int size, uint32_t color);
void ov_icon_chip(OvCanvas *c, int x, int y, int size, uint32_t color);
void ov_icon_sd(OvCanvas *c, int x, int y, int size, uint32_t color);

// Image blitting (RGBA8888, rounded-corner antialiased clip + bilinear scale)
void ov_blit_rgba_rrect(OvCanvas *c, int dx, int dy, int dw, int dh, float r, const uint32_t *src, int sw, int sh);

// Heritage damask wallpaper, decoded and pre-darkened once, then tiled.
void ov_draw_damask_bg(OvCanvas *c);

// UI themes (0 = Forest Damask default, 1 = Crimson Velvet, 2 = Midnight Obsidian, 3 = Cyber Neon,
// 4 = Sakura Rose, 5 = Kitty Peach, 6 = Lavender Kitty). Kitty themes use the ov_bg_kitty.h wallpaper tile.
// Colours authored in the Forest palette are remapped to the active theme by the draw primitives.
int  ov_theme_count(void);
int  ov_theme_get(void);
const char *ov_theme_name(int idx);
void ov_theme_set(int idx);
void ov_theme_load(void);   // reads sdmc:/switch/ouncevault/theme.cfg, defaults to theme 0
bool ov_theme_save(void);   // writes sdmc:/switch/ouncevault/theme.cfg
