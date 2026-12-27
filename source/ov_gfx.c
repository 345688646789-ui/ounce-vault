#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#include "ov_gfx.h"
#include "font_data.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static stbtt_fontinfo g_fonts[2];
static bool g_gfx_ready = false;

typedef struct {
    uint32_t key; // hash key
    uint32_t codepoint;
    uint16_t size_px;
    uint8_t  weight;
    bool     used;
    int      w, h;
    int      xoff, yoff;
    int      advance;
    uint8_t *bitmap;
} GlyphEntry;

#define GLYPH_CACHE_SIZE 2048
static GlyphEntry g_cache[GLYPH_CACHE_SIZE];

bool ov_gfx_init(void) {
    if (g_gfx_ready) return true;
    memset(g_cache, 0, sizeof(g_cache));
    if (!stbtt_InitFont(&g_fonts[OV_FONT_REGULAR], g_font_regular, 0)) return false;
    if (!stbtt_InitFont(&g_fonts[OV_FONT_BOLD], g_font_bold, 0)) return false;
    g_gfx_ready = true;
    return true;
}

void ov_gfx_shutdown(void) {
    if (!g_gfx_ready) return;
    for (int i = 0; i < GLYPH_CACHE_SIZE; ++i) {
        if (g_cache[i].bitmap) {
            free(g_cache[i].bitmap);
            g_cache[i].bitmap = NULL;
        }
        g_cache[i].used = false;
    }
    g_gfx_ready = false;
}

static inline uint32_t blend_px(uint32_t dst, uint32_t src, uint32_t alpha) {
    if (alpha == 0) return dst;
    if (alpha >= 255) return src | 0xFF000000u;
    uint32_t inv = 255 - alpha;
    uint32_t r = ((src & 0xFFu) * alpha + (dst & 0xFFu) * inv + 127) / 255;
    uint32_t g = (((src >> 8) & 0xFFu) * alpha + ((dst >> 8) & 0xFFu) * inv + 127) / 255;
    uint32_t b = (((src >> 16) & 0xFFu) * alpha + ((dst >> 16) & 0xFFu) * inv + 127) / 255;
    return r | (g << 8) | (b << 16) | 0xFF000000u;
}

static inline uint32_t lerp_color(uint32_t a, uint32_t b, float t) {
    if (t <= 0.0f) return a;
    if (t >= 1.0f) return b;
    uint8_t r = (uint8_t)((a & 0xFF) + ((int)(b & 0xFF) - (int)(a & 0xFF)) * t);
    uint8_t g = (uint8_t)(((a >> 8) & 0xFF) + ((int)((b >> 8) & 0xFF) - (int)((a >> 8) & 0xFF)) * t);
    uint8_t bl = (uint8_t)(((a >> 16) & 0xFF) + ((int)((b >> 16) & 0xFF) - (int)((a >> 16) & 0xFF)) * t);
    uint8_t al = (uint8_t)(((a >> 24) & 0xFF) + ((int)((b >> 24) & 0xFF) - (int)((a >> 24) & 0xFF)) * t);
    return ov_rgba(r, g, bl, al);
}

static inline void put_px_alpha(OvCanvas *c, int x, int y, uint32_t color, uint32_t cov) {
    if (x < 0 || y < 0 || x >= c->width || y >= c->height) return;
    uint32_t sa = (color >> 24) & 0xFFu;
    uint32_t a = (sa * cov + 127) / 255;
    if (a == 0) return;
    uint32_t *dst = &c->pixels[y * c->stride_px + x];
    *dst = blend_px(*dst, color, a);
}

void ov_fill_rect(OvCanvas *c, int x, int y, int w, int h, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > c->width ? c->width : x + w;
    int y1 = y + h > c->height ? c->height : y + h;
    uint32_t sa = (color >> 24) & 0xFFu;
    if (sa == 0) return;
    if (sa == 255) {
        uint32_t opaque = color | 0xFF000000u;
        for (int py = y0; py < y1; ++py) {
            uint32_t *row = &c->pixels[py * c->stride_px];
            for (int px = x0; px < x1; ++px) row[px] = opaque;
        }
    } else {
        for (int py = y0; py < y1; ++py) {
            uint32_t *row = &c->pixels[py * c->stride_px];
            for (int px = x0; px < x1; ++px) row[px] = blend_px(row[px], color, sa);
        }
    }
}

void ov_fill_vgrad(OvCanvas *c, int x, int y, int w, int h, uint32_t top, uint32_t bot) {
    if (w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > c->width ? c->width : x + w;
    int y1 = y + h > c->height ? c->height : y + h;
    float denom = h > 1 ? (float)(h - 1) : 1.0f;
    for (int py = y0; py < y1; ++py) {
        float t = (float)(py - y) / denom;
        uint32_t col = lerp_color(top, bot, t);
        uint32_t sa = (col >> 24) & 0xFFu;
        uint32_t *row = &c->pixels[py * c->stride_px];
        if (sa == 255) {
            uint32_t op = col | 0xFF000000u;
            for (int px = x0; px < x1; ++px) row[px] = op;
        } else {
            for (int px = x0; px < x1; ++px) row[px] = blend_px(row[px], col, sa);
        }
    }
}

void ov_fill_hgrad(OvCanvas *c, int x, int y, int w, int h, uint32_t left, uint32_t right) {
    if (w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > c->width ? c->width : x + w;
    int y1 = y + h > c->height ? c->height : y + h;
    float denom = w > 1 ? (float)(w - 1) : 1.0f;
    for (int px = x0; px < x1; ++px) {
        float t = (float)(px - x) / denom;
        uint32_t col = lerp_color(left, right, t);
        uint32_t sa = (col >> 24) & 0xFFu;
        for (int py = y0; py < y1; ++py) {
            uint32_t *dst = &c->pixels[py * c->stride_px + px];
            *dst = blend_px(*dst, col, sa);
        }
    }
}

static inline float sdf_rrect(float px, float py, float bx, float by, float r) {
    float qx = fabsf(px) - bx + r;
    float qy = fabsf(py) - by + r;
    float ax = qx > 0.0f ? qx : 0.0f;
    float ay = qy > 0.0f ? qy : 0.0f;
    float m = qx > qy ? qx : qy;
    return sqrtf(ax * ax + ay * ay) + (m < 0.0f ? m : 0.0f) - r;
}

void ov_fill_rrect(OvCanvas *c, int x, int y, int w, int h, float r, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    uint32_t sa = (color >> 24) & 0xFFu;
    if (sa == 0) return;
    if (r > w * 0.5f) r = w * 0.5f;
    if (r > h * 0.5f) r = h * 0.5f;

    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > c->width ? c->width : x + w;
    int y1 = y + h > c->height ? c->height : y + h;
    float cx = x + w * 0.5f;
    float cy = y + h * 0.5f;
    float bx = w * 0.5f;
    float by = h * 0.5f;
    int ri = (int)ceilf(r) + 1;

    for (int py = y0; py < y1; ++py) {
        uint32_t *row = &c->pixels[py * c->stride_px];
        bool in_mid_y = (py >= y + ri && py < y + h - ri);
        for (int px = x0; px < x1; ++px) {
            if (in_mid_y && px >= x + 1 && px < x + w - 1) {
                row[px] = (sa == 255) ? (color | 0xFF000000u) : blend_px(row[px], color, sa);
                continue;
            }
            float d = sdf_rrect((px + 0.5f) - cx, (py + 0.5f) - cy, bx, by, r);
            if (d <= -0.5f) {
                row[px] = (sa == 255) ? (color | 0xFF000000u) : blend_px(row[px], color, sa);
            } else if (d < 0.5f) {
                uint32_t cov = (uint32_t)((0.5f - d) * 255.0f);
                uint32_t a = (sa * cov + 127) / 255;
                row[px] = blend_px(row[px], color, a);
            }
        }
    }
}

void ov_fill_rrect_hgrad(OvCanvas *c, int x, int y, int w, int h, float r, uint32_t left, uint32_t right) {
    if (w <= 0 || h <= 0) return;
    if (r > w * 0.5f) r = w * 0.5f;
    if (r > h * 0.5f) r = h * 0.5f;

    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > c->width ? c->width : x + w;
    int y1 = y + h > c->height ? c->height : y + h;
    float cx = x + w * 0.5f;
    float cy = y + h * 0.5f;
    float bx = w * 0.5f;
    float by = h * 0.5f;
    float denom = w > 1 ? (float)(w - 1) : 1.0f;

    for (int py = y0; py < y1; ++py) {
        uint32_t *row = &c->pixels[py * c->stride_px];
        for (int px = x0; px < x1; ++px) {
            float d = sdf_rrect((px + 0.5f) - cx, (py + 0.5f) - cy, bx, by, r);
            if (d < 0.5f) {
                uint32_t col = lerp_color(left, right, (float)(px - x) / denom);
                uint32_t sa = (col >> 24) & 0xFFu;
                uint32_t cov = d <= -0.5f ? 255 : (uint32_t)((0.5f - d) * 255.0f);
                uint32_t a = (sa * cov + 127) / 255;
                row[px] = blend_px(row[px], col, a);
            }
        }
    }
}

void ov_stroke_rrect(OvCanvas *c, int x, int y, int w, int h, float r, float thickness, uint32_t color) {
    if (w <= 0 || h <= 0 || thickness <= 0.0f) return;
    uint32_t sa = (color >> 24) & 0xFFu;
    if (sa == 0) return;
    if (r > w * 0.5f) r = w * 0.5f;
    if (r > h * 0.5f) r = h * 0.5f;

    int pad = (int)ceilf(thickness) + 1;
    int x0 = x - pad < 0 ? 0 : x - pad;
    int y0 = y - pad < 0 ? 0 : y - pad;
    int x1 = x + w + pad > c->width ? c->width : x + w + pad;
    int y1 = y + h + pad > c->height ? c->height : y + h + pad;
    float cx = x + w * 0.5f;
    float cy = y + h * 0.5f;
    float bx = w * 0.5f;
    float by = h * 0.5f;
    float half_t = thickness * 0.5f;
    int ri = (int)ceilf(r + thickness) + 2;

    for (int py = y0; py < y1; ++py) {
        uint32_t *row = &c->pixels[py * c->stride_px];
        bool in_mid_y = (py >= y + ri && py < y + h - ri);
        for (int px = x0; px < x1; ++px) {
            if (in_mid_y && px >= x + pad + 1 && px < x + w - pad - 1) {
                px = x + w - pad - 2; // skip hollow interior
                continue;
            }
            float d = fabsf(sdf_rrect((px + 0.5f) - cx, (py + 0.5f) - cy, bx, by, r)) - half_t;
            if (d < 0.5f) {
                uint32_t cov = d <= -0.5f ? 255 : (uint32_t)((0.5f - d) * 255.0f);
                uint32_t a = (sa * cov + 127) / 255;
                row[px] = blend_px(row[px], color, a);
            }
        }
    }
}

void ov_fill_circle(OvCanvas *c, float cx, float cy, float r, uint32_t color) {
    uint32_t sa = (color >> 24) & 0xFFu;
    if (sa == 0 || r <= 0.0f) return;
    int x0 = (int)floorf(cx - r - 1.0f); if (x0 < 0) x0 = 0;
    int y0 = (int)floorf(cy - r - 1.0f); if (y0 < 0) y0 = 0;
    int x1 = (int)ceilf(cx + r + 1.0f);  if (x1 > c->width) x1 = c->width;
    int y1 = (int)ceilf(cy + r + 1.0f);  if (y1 > c->height) y1 = c->height;
    for (int py = y0; py < y1; ++py) {
        uint32_t *row = &c->pixels[py * c->stride_px];
        float dy = (py + 0.5f) - cy;
        for (int px = x0; px < x1; ++px) {
            float dx = (px + 0.5f) - cx;
            float d = sqrtf(dx * dx + dy * dy) - r;
            if (d < 0.5f) {
                uint32_t cov = d <= -0.5f ? 255 : (uint32_t)((0.5f - d) * 255.0f);
                row[px] = blend_px(row[px], color, (sa * cov + 127) / 255);
            }
        }
    }
}

void ov_draw_glow(OvCanvas *c, float cx, float cy, float rx, float ry, uint32_t color, float max_alpha) {
    int x0 = (int)(cx - rx); if (x0 < 0) x0 = 0;
    int y0 = (int)(cy - ry); if (y0 < 0) y0 = 0;
    int x1 = (int)(cx + rx); if (x1 > c->width) x1 = c->width;
    int y1 = (int)(cy + ry); if (y1 > c->height) y1 = c->height;
    for (int py = y0; py < y1; ++py) {
        uint32_t *row = &c->pixels[py * c->stride_px];
        float dy = (py - cy) / ry;
        float dy2 = dy * dy;
        for (int px = x0; px < x1; ++px) {
            float dx = (px - cx) / rx;
            float d2 = dx * dx + dy2;
            if (d2 < 1.0f) {
                float f = 1.0f - d2;
                float a = f * f * max_alpha * 255.0f;
                if (a > 0.5f) row[px] = blend_px(row[px], color, (uint32_t)a);
            }
        }
    }
}

// UTF-8 decoder
static uint32_t next_utf8(const char **p) {
    const unsigned char *s = (const unsigned char *)(*p);
    if (!*s) return 0;
    uint32_t cp;
    if (s[0] < 0x80) { cp = s[0]; *p += 1; }
    else if ((s[0] & 0xE0) == 0xC0 && s[1]) { cp = ((s[0] & 0x1F) << 6) | (s[1] & 0x3F); *p += 2; }
    else if ((s[0] & 0xF0) == 0xE0 && s[1] && s[2]) { cp = ((s[0] & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F); *p += 3; }
    else if ((s[0] & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) { cp = ((s[0] & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F); *p += 4; }
    else { cp = '?'; *p += 1; }
    return cp;
}

static GlyphEntry *get_glyph(OvFontWeight weight, float size_px, uint32_t cp) {
    uint16_t sz = (uint16_t)(size_px + 0.5f);
    uint32_t h = (cp * 2654435761u) ^ ((uint32_t)sz << 16) ^ ((uint32_t)weight << 28);
    uint32_t idx = h & (GLYPH_CACHE_SIZE - 1);
    for (int probe = 0; probe < 16; ++probe) {
        GlyphEntry *e = &g_cache[(idx + probe) & (GLYPH_CACHE_SIZE - 1)];
        if (e->used && e->codepoint == cp && e->size_px == sz && e->weight == (uint8_t)weight) {
            return e;
        }
        if (!e->used) {
            stbtt_fontinfo *fi = &g_fonts[weight];
            float scale = stbtt_ScaleForPixelHeight(fi, (float)sz);
            int adv = 0, lsb = 0;
            stbtt_GetCodepointHMetrics(fi, (int)cp, &adv, &lsb);
            int w = 0, h_px = 0, xoff = 0, yoff = 0;
            uint8_t *bmp = stbtt_GetCodepointBitmap(fi, scale, scale, (int)cp, &w, &h_px, &xoff, &yoff);
            e->used = true;
            e->codepoint = cp;
            e->size_px = sz;
            e->weight = (uint8_t)weight;
            e->w = w;
            e->h = h_px;
            e->xoff = xoff;
            e->yoff = yoff;
            e->advance = (int)roundf(adv * scale);
            e->bitmap = bmp;
            return e;
        }
    }
    // Evict slot idx if full
    GlyphEntry *e = &g_cache[idx];
    if (e->bitmap) free(e->bitmap);
    stbtt_fontinfo *fi = &g_fonts[weight];
    float scale = stbtt_ScaleForPixelHeight(fi, (float)sz);
    int adv = 0, lsb = 0;
    stbtt_GetCodepointHMetrics(fi, (int)cp, &adv, &lsb);
    int w = 0, h_px = 0, xoff = 0, yoff = 0;
    uint8_t *bmp = stbtt_GetCodepointBitmap(fi, scale, scale, (int)cp, &w, &h_px, &xoff, &yoff);
    e->used = true;
    e->codepoint = cp;
    e->size_px = sz;
    e->weight = (uint8_t)weight;
    e->w = w;
    e->h = h_px;
    e->xoff = xoff;
    e->yoff = yoff;
    e->advance = (int)roundf(adv * scale);
    e->bitmap = bmp;
    return e;
}

int ov_text_width(OvFontWeight weight, float size_px, const char *utf8) {
    if (!g_gfx_ready || !utf8) return 0;
    int total = 0;
    const char *p = utf8;
    while (*p) {
        uint32_t cp = next_utf8(&p);
        GlyphEntry *g = get_glyph(weight, size_px, cp);
        if (g) total += g->advance;
    }
    return total;
}

void ov_draw_text(OvCanvas *c, OvFontWeight weight, float size_px, int x, int y, uint32_t color, const char *utf8) {
    if (!g_gfx_ready || !utf8) return;
    stbtt_fontinfo *fi = &g_fonts[weight];
    float scale = stbtt_ScaleForPixelHeight(fi, size_px);
    int ascent = 0, descent = 0, line_gap = 0;
    stbtt_GetFontVMetrics(fi, &ascent, &descent, &line_gap);
    int baseline = y + (int)roundf(ascent * scale);

    int pen_x = x;
    const char *p = utf8;
    while (*p) {
        uint32_t cp = next_utf8(&p);
        GlyphEntry *g = get_glyph(weight, size_px, cp);
        if (!g) continue;
        if (g->bitmap && g->w > 0 && g->h > 0) {
            int gx = pen_x + g->xoff;
            int gy = baseline + g->yoff;
            for (int row = 0; row < g->h; ++row) {
                int py = gy + row;
                if (py < 0 || py >= c->height) continue;
                for (int col = 0; col < g->w; ++col) {
                    int px = gx + col;
                    if (px < 0 || px >= c->width) continue;
                    uint8_t cov = g->bitmap[row * g->w + col];
                    if (cov > 0) put_px_alpha(c, px, py, color, cov);
                }
            }
        }
        pen_x += g->advance;
    }
}

void ov_draw_text_right(OvCanvas *c, OvFontWeight weight, float size_px, int right_x, int y, uint32_t color, const char *utf8) {
    int w = ov_text_width(weight, size_px, utf8);
    ov_draw_text(c, weight, size_px, right_x - w, y, color, utf8);
}

void ov_draw_text_center(OvCanvas *c, OvFontWeight weight, float size_px, int cx, int y, uint32_t color, const char *utf8) {
    int w = ov_text_width(weight, size_px, utf8);
    ov_draw_text(c, weight, size_px, cx - w / 2, y, color, utf8);
}

void ov_draw_text_ellipsis(OvCanvas *c, OvFontWeight weight, float size_px, int x, int y, int max_w, uint32_t color, const char *utf8) {
    if (!utf8) return;
    if (ov_text_width(weight, size_px, utf8) <= max_w) {
        ov_draw_text(c, weight, size_px, x, y, color, utf8);
        return;
    }
    int ell_w = ov_text_width(weight, size_px, "...");
    char buf[512];
    int out_len = 0;
    int cur_w = 0;
    const char *p = utf8;
    while (*p && out_len < (int)sizeof(buf) - 5) {
        const char *prev = p;
        uint32_t cp = next_utf8(&p);
        GlyphEntry *g = get_glyph(weight, size_px, cp);
        int adv = g ? g->advance : 0;
        if (cur_w + adv + ell_w > max_w) break;
        int char_bytes = (int)(p - prev);
        if (out_len + char_bytes >= (int)sizeof(buf) - 4) break;
        memcpy(buf + out_len, prev, (size_t)char_bytes);
        out_len += char_bytes;
        cur_w += adv;
    }
    memcpy(buf + out_len, "...", 4);
    ov_draw_text(c, weight, size_px, x, y, color, buf);
}

// =========================================================================
// Crisp Vector Icons
// =========================================================================

void ov_icon_vault(OvCanvas *c, int x, int y, int size, uint32_t accent, uint32_t core) {
    // Shield outer rounded card + inner lock core
    ov_fill_rrect(c, x, y, size, size, size * 0.26f, ov_rgba(16, 42, 67, 255));
    ov_stroke_rrect(c, x, y, size, size, size * 0.26f, 2.0f, accent);
    int pad = size / 4;
    ov_fill_rrect(c, x + pad, y + size / 2 - 2, size - pad * 2, size / 2 - pad + 4, 4.0f, core);
    ov_stroke_rrect(c, x + pad + 4, y + pad - 1, size - pad * 2 - 8, size / 3, 5.0f, 2.5f, core);
    ov_fill_circle(c, x + size * 0.5f, y + size * 0.64f, size * 0.08f, ov_rgb(11, 15, 25));
}

void ov_icon_folder(OvCanvas *c, int x, int y, int size, uint32_t color) {
    int tab_w = (int)(size * 0.44f);
    int tab_h = (int)(size * 0.24f);
    ov_fill_rrect(c, x, y + 2, tab_w, tab_h + 4, 3.0f, color);
    ov_fill_rrect(c, x, y + tab_h, size, (int)(size * 0.68f), 4.0f, color);
    // subtle top highlight strip
    ov_fill_rect(c, x + 2, y + tab_h + 1, size - 4, 2, ov_rgba(255, 255, 255, 45));
}

void ov_icon_file(OvCanvas *c, int x, int y, int size, uint32_t color, uint32_t fold_color) {
    int w = (int)(size * 0.78f);
    int ox = x + (size - w) / 2;
    ov_fill_rrect(c, ox, y + 1, w, size - 2, 3.0f, color);
    int fold = (int)(w * 0.34f);
    ov_fill_rect(c, ox + w - fold, y + 1, fold, fold, fold_color);
    // 2 subtle text lines inside
    ov_fill_rect(c, ox + 4, y + size / 2, w - 8, 2, ov_rgba(11, 15, 25, 110));
    ov_fill_rect(c, ox + 4, y + size / 2 + 5, w - 11, 2, ov_rgba(11, 15, 25, 110));
}

void ov_icon_lock(OvCanvas *c, int x, int y, int size, uint32_t color) {
    int bw = (int)(size * 0.76f);
    int bh = (int)(size * 0.52f);
    int bx = x + (size - bw) / 2;
    int by = y + size - bh - 1;
    // shackle
    int sw = (int)(bw * 0.64f);
    int sx = x + (size - sw) / 2;
    ov_stroke_rrect(c, sx, y + 1, sw, (int)(size * 0.52f), sw * 0.45f, 2.0f, color);
    // body
    ov_fill_rrect(c, bx, by, bw, bh, 2.5f, color);
    // keyhole
    ov_fill_circle(c, x + size * 0.5f, by + bh * 0.45f, 1.8f, ov_rgb(15, 23, 42));
}

void ov_icon_usb(OvCanvas *c, int x, int y, int size, uint32_t color) {
    // Sleek USB-C plug/cable icon
    int cw = (int)(size * 0.52f);
    int ch = (int)(size * 0.30f);
    int cx = x + (size - cw) / 2;
    // Plug tip
    ov_fill_rrect(c, cx + 3, y + 2, cw - 6, ch, 3.0f, color);
    // Connector body
    ov_fill_rrect(c, cx, y + ch, cw, (int)(size * 0.38f), 4.0f, color);
    // Inner USB-C pill slit
    ov_fill_rrect(c, cx + 4, y + ch + (int)(size * 0.14f), cw - 8, 4, 2.0f, ov_rgb(15, 23, 42));
    // Cable stem
    int sw = (int)(size * 0.16f);
    if (sw < 3) sw = 3;
    ov_fill_rrect(c, x + (size - sw) / 2, y + ch + (int)(size * 0.36f), sw, (int)(size * 0.28f), 2.0f, color);
}

void ov_icon_chip(OvCanvas *c, int x, int y, int size, uint32_t color) {
    int pad = 3;
    ov_stroke_rrect(c, x + pad, y + pad, size - pad * 2, size - pad * 2, 3.0f, 1.8f, color);
    ov_fill_rrect(c, x + pad + 4, y + pad + 4, size - pad * 2 - 8, size - pad * 2 - 8, 2.0f, color);
    // pins
    for (int i = 0; i < 3; ++i) {
        int pos = x + pad + 3 + i * ((size - pad * 2 - 6) / 2);
        ov_fill_rect(c, pos, y, 2, 3, color);
        ov_fill_rect(c, pos, y + size - 3, 2, 3, color);
    }
}

void ov_icon_sd(OvCanvas *c, int x, int y, int size, uint32_t color) {
    int w = (int)(size * 0.78f);
    int ox = x + (size - w) / 2;
    ov_fill_rrect(c, ox, y + 1, w, size - 2, 3.0f, color);
    // gold-ish dark contact stripes at top
    for (int i = 0; i < 3; ++i) {
        ov_fill_rect(c, ox + 3 + i * 4, y + 4, 2, 5, ov_rgb(15, 23, 42));
    }
}
