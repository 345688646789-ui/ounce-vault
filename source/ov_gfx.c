#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#include "ov_gfx.h"
#include "ov_audio.h"
#include "ov_bg_damask.h"
#include "ov_bg_kitty.h"
#include "stb_image.h"
#include "font_data.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sys/stat.h>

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


// =========================================================================
// UI themes. Every UI colour in the app is authored in the Forest Damask
// palette; the low-level draw primitives remap those colours to the active
// theme (matching RGB only, preserving alpha). Theme 0 is the identity map,
// so the default look is pixel-identical to the original.
// =========================================================================
#define OV_THEME_COUNT 9

typedef struct {
    const char *name;
    const char *tag;
    uint8_t bg_base[3];   // damask shadow tint / kitty wallpaper base
    float   bg_gain[3];   // per-channel pattern contrast gain
    uint8_t fallback_top[3], fallback_bot[3];
    uint8_t bg_pattern;   // 0 = heritage damask, 1 = kitty & paw-print tile
    uint8_t kitty_ink[3]; // colour the kitty motifs are tinted toward
    float   kitty_strength; // 0..1 motif opacity (kept low so text stays readable)
} OvThemeDef;

static const OvThemeDef g_themes[OV_THEME_COUNT] = {
    { "Forest Damask",     "Heritage",    { 0x16, 0x21, 0x18 }, { 1.00f, 1.00f, 1.00f }, { 0x17, 0x22, 0x19 }, { 0x1E, 0x2C, 0x20 }, 0, { 0, 0, 0 }, 0.0f },
    { "Crimson Velvet",    "Velvet",      { 0x24, 0x0F, 0x16 }, { 0.95f, 0.62f, 0.62f }, { 0x22, 0x10, 0x17 }, { 0x2C, 0x16, 0x1E }, 0, { 0, 0, 0 }, 0.0f },
    { "Midnight Obsidian", "Obsidian",    { 0x12, 0x14, 0x18 }, { 0.75f, 0.82f, 0.95f }, { 0x16, 0x1A, 0x20 }, { 0x1E, 0x24, 0x2C }, 0, { 0, 0, 0 }, 0.0f },
    { "Cyber Neon",        "Neon",        { 0x12, 0x0C, 0x24 }, { 0.70f, 0.62f, 1.05f }, { 0x18, 0x12, 0x2C }, { 0x22, 0x1A, 0x38 }, 0, { 0, 0, 0 }, 0.0f },
    { "Sakura Rose",       "Blossom",     { 0x2A, 0x14, 0x1F }, { 0.95f, 0.58f, 0.74f }, { 0x28, 0x14, 0x1E }, { 0x34, 0x1B, 0x27 }, 0, { 0, 0, 0 }, 0.0f },
    { "Kitty Peach",       "Kitty",       { 0x2C, 0x1D, 0x19 }, { 1.00f, 1.00f, 1.00f }, { 0x2A, 0x1C, 0x18 }, { 0x36, 0x25, 0x20 }, 1, { 0xFF, 0xCF, 0xB4 }, 0.34f },
    { "Lavender Kitty",    "Kitty",       { 0x21, 0x17, 0x33 }, { 1.00f, 1.00f, 1.00f }, { 0x20, 0x16, 0x31 }, { 0x2A, 0x1E, 0x3E }, 1, { 0xE2, 0xCC, 0xFF }, 0.34f },
    { "Cobalt Damask",     "PlayStation", { 0x0B, 0x16, 0x2E }, { 0.56f, 0.78f, 1.18f }, { 0x0D, 0x1A, 0x36 }, { 0x13, 0x25, 0x4A }, 0, { 0, 0, 0 }, 0.0f },
    { "Emerald Velvet",    "Xbox",        { 0x0B, 0x1A, 0x11 }, { 0.55f, 1.12f, 0.65f }, { 0x0D, 0x1D, 0x13 }, { 0x14, 0x2B, 0x1D }, 0, { 0, 0, 0 }, 0.0f },
};

// src RGB (0xRRGGBB) -> destination RGB per theme (index 0 unused = identity)
typedef struct {
    uint32_t src;
    uint32_t dst[OV_THEME_COUNT];
} OvThemeMapEntry;

static const OvThemeMapEntry g_theme_map[] = {
    // surfaces
    { 0x121C15, { 0, 0x1A0B10, 0x0C0E12, 0x0B0716, 0x1E0E16, 0x201410, 0x160F24, 0x081022, 0x08120C } }, // footer, progress tracks
    { 0x141E16, { 0, 0x1E1016, 0x14181E, 0x160F28, 0x26131C, 0x281A15, 0x1C1430, 0x0C162C, 0x0C1710 } }, // log inset, icon details
    { 0x172219, { 0, 0x221017, 0x161A20, 0x18122C, 0x2E1722, 0x2E1E19, 0x221836, 0x0F1C36, 0x0F1D14 } }, // dark surfaces, toast
    { 0x1E2C20, { 0, 0x2C161E, 0x1E242C, 0x221A38, 0x3C1E2C, 0x3C2822, 0x2E2246, 0x142546, 0x15271C } }, // cards
    { 0x263728, { 0, 0x3A1E28, 0x28303A, 0x2E2448, 0x4C2838, 0x4C342C, 0x3C2E5A, 0x1C325C, 0x1D3626 } }, // button chips
    { 0x2A3E2C, { 0, 0x4A2430, 0x2C3848, 0x3A2A62, 0x5E3246, 0x5E4034, 0x4A3A6E, 0x203C6E, 0x1F442B } }, // selected row
    { 0x2C402E, { 0, 0x4E2834, 0x303C4C, 0x3E2C68, 0x623446, 0x624436, 0x4E3C72, 0x244278, 0x234B30 } }, // selected row
    { 0x2E402E, { 0, 0x4C2632, 0x2E3A4A, 0x3C2A66, 0x603446, 0x604234, 0x4C3A70, 0x224074, 0x21482E } }, // selected row
    { 0x3A3222, { 0, 0x4A3420, 0x3A3424, 0x3A2A28, 0x5A3430, 0x5A3C28, 0x4A3450, 0x363428, 0x38321E } }, // selected warning row
    { 0x0C140E, { 0, 0x12080C, 0x080A0E, 0x080614, 0x160A10, 0x160E0C, 0x0E0A1A, 0x060B18, 0x060D08 } }, // modal dim overlay
    { 0x102A43, { 0, 0x3A1822, 0x1A2836, 0x241848, 0x4A2234, 0x4A2E26, 0x34265A, 0x122A54, 0x12321E } }, // vault icon plate
    // borders
    { 0x3D523F, { 0, 0x6B3E4A, 0x3E4A5A, 0x4C3C74, 0x7E4A5E, 0x7A564A, 0x5E4C84, 0x2D4B7A, 0x2A5238 } },
    { 0x546A4D, { 0, 0x8A5A62, 0x5A6A7C, 0x6A58A0, 0xA4667C, 0xA07464, 0x8470AE, 0x426AA2, 0x3B734E } },
    { 0x5E7360, { 0, 0x8A6A70, 0x6A7684, 0x7A6E9A, 0xA8788A, 0xA48478, 0x8E80AE, 0x527AB0, 0x4C805E } },
    // accents
    { 0x6E8F63, { 0, 0xC4A46A, 0x7EB4D0, 0x3AD8F0, 0xE88AA6, 0xF0A888, 0xB79AF0, 0x2E7CF6, 0x22A846 } }, // tab fill, glow
    { 0x6FA89B, { 0, 0xE0C48A, 0x9AD8F2, 0x3DF0FF, 0xF4A8BC, 0xF6BE9E, 0xCBB2F6, 0x4DC4FF, 0x3CE068 } }, // slate-teal accent
    { 0x85A876, { 0, 0xD8B878, 0xA8C8DC, 0x5CE1FF, 0xF2A0B6, 0xF4B494, 0xC4A8F2, 0x5AA8FF, 0x4CEB78 } }, // selection border / bars
    { 0xC8B57A, { 0, 0xE6D0A0, 0xD8E2EC, 0xFF4FD8, 0xF8CCD8, 0xFBE0CC, 0xF4C4E4, 0xD8E6F8, 0xC8F0D2 } }, // antique brass -> champagne / silver / mint
    { 0x38BDF8, { 0, 0xE4C98A, 0x8ED4F0, 0x3DF0FF, 0xF2AEC0, 0xF6C4A8, 0xCDB6F6, 0x60C8FF, 0x52F080 } }, // legacy hover border
    // status
    { 0x7AC283, { 0, 0xE8C98A, 0x8FE3C0, 0x5CFFB0, 0xF4B8C8, 0xC8E6B4, 0xB4E8CC, 0x6CE6B8, 0x5CF288 } }, // success
    { 0xD9B45A, { 0, 0xF0C878, 0xE8C878, 0xFFC857, 0xF6D2A0, 0xF6D29A, 0xF2D49E, 0xF2CA6E, 0xF0CA62 } }, // warning gold
    { 0xD96B6B, { 0, 0xFF8A8A, 0xFF7A8A, 0xFF5C9A, 0xFF9AAA, 0xFF9A8E, 0xFF9AB8, 0xFF788A, 0xFF7878 } }, // error
    // text
    { 0xF1F3E8, { 0, 0xF8F0E0, 0xF4F7FB, 0xF6F2FF, 0xFFF4F0, 0xFFF6EE, 0xF8F3FF, 0xF2F7FF, 0xF2FBF4 } }, // primary
    { 0xB7C6B0, { 0, 0xE4D2BE, 0xD0D8E2, 0xD4CCF0, 0xF0D2D8, 0xF0D8CA, 0xDCD0F2, 0xC6D8F2, 0xC4DEC9 } }, // secondary
    { 0x7E917A, { 0, 0xB89890, 0x93A1B0, 0x9C90C8, 0xD2AAB4, 0xD0AEA0, 0xB4A6D4, 0x85A0C8, 0x82A68A } }, // muted
};

static int g_theme = 0;
static bool g_theme_remap = true;
static OvUiLayout g_layout = OV_LAYOUT_CLASSIC;

static uint32_t ov_theme_map_for(uint32_t color, int theme) {
    if (theme <= 0 || theme >= OV_THEME_COUNT) return color;
    uint32_t rgb = ((color & 0xFFu) << 16) | (color & 0xFF00u) | ((color >> 16) & 0xFFu);
    for (size_t i = 0; i < sizeof(g_theme_map) / sizeof(g_theme_map[0]); i++) {
        if (g_theme_map[i].src == rgb) {
            uint32_t d = g_theme_map[i].dst[theme];
            return (color & 0xFF000000u) | ((d >> 16) & 0xFFu) | (d & 0xFF00u) | ((d & 0xFFu) << 16);
        }
    }
    return color;
}

static uint32_t ov_theme_map(uint32_t color) {
    if (!g_theme_remap || g_theme == 0) return color;
    return ov_theme_map_for(color, g_theme);
}

void ov_theme_set_remap(bool on) { g_theme_remap = on; }
int ov_theme_count(void) { return OV_THEME_COUNT; }
int ov_theme_get(void) { return g_theme; }
const char *ov_theme_name(int idx) {
    if (idx < 0 || idx >= OV_THEME_COUNT) idx = 0;
    return g_themes[idx].name;
}
const char *ov_theme_tag(int idx) {
    if (idx < 0 || idx >= OV_THEME_COUNT) idx = 0;
    return g_themes[idx].tag;
}
void ov_theme_swatches(int idx, OvThemeSwatches *out) {
    if (!out) return;
    if (idx < 0 || idx >= OV_THEME_COUNT) idx = 0;
    const OvThemeDef *t = &g_themes[idx];
    out->bg        = ov_rgb(t->bg_base[0], t->bg_base[1], t->bg_base[2]);
    out->card      = ov_theme_map_for(ov_rgb(0x1E, 0x2C, 0x20), idx);
    out->accent    = ov_theme_map_for(ov_rgb(0x6F, 0xA8, 0x9B), idx);
    out->highlight = ov_theme_map_for(ov_rgb(0xC8, 0xB5, 0x7A), idx);
    out->text      = ov_theme_map_for(ov_rgb(0xF1, 0xF3, 0xE8), idx);
}

static const char * const g_layout_names[OV_LAYOUT_COUNT] = {
    "Classic",
    "Console Cards",
    "Command Rail",
    "Bottom Dock",
};

static const char * const g_layout_descs[OV_LAYOUT_COUNT] = {
    "Top segmented tab bar, classic full-width cards & footer",
    "Clean pill tabs, elevated cards & right quick-action inspector",
    "Left vertical tab rail, top status telemetry & 2-col workspace",
    "Spacious top canvas & floating touchscreen bottom dock",
};

int ov_layout_count(void) { return OV_LAYOUT_COUNT; }
OvUiLayout ov_layout_get(void) { return g_layout; }
const char *ov_layout_name(int idx) {
    if (idx < 0 || idx >= OV_LAYOUT_COUNT) idx = 0;
    return g_layout_names[idx];
}
const char *ov_layout_desc(int idx) {
    if (idx < 0 || idx >= OV_LAYOUT_COUNT) idx = 0;
    return g_layout_descs[idx];
}
void ov_layout_set(OvUiLayout layout) {
    int v = (int)layout;
    if (v < 0 || v >= OV_LAYOUT_COUNT) v = 0;
    g_layout = (OvUiLayout)v;
}

static uint32_t *g_damask = NULL;
static uint32_t *g_damask_src = NULL;
static int g_damask_w = 0, g_damask_h = 0;
static int g_damask_tinted_for = -1;

static void damask_tint(int theme) {
    if (!g_damask || !g_damask_src || g_damask_tinted_for == theme) return;
    int n = g_damask_w * g_damask_h;
    if (theme == 0) {
        // Blend the motif toward deep forest #162118 so the pattern stays atmospheric (~32% of the source).
        const int dr = 0x16, dg = 0x21, db = 0x18;
        const int keep = 82; // ~32%
        for (int i = 0; i < n; i++) {
            uint32_t p = g_damask_src[i];
            int r = (int)(p & 0xFF), g = (int)((p >> 8) & 0xFF), b = (int)((p >> 16) & 0xFF);
            r = (r * keep + dr * (255 - keep) + 127) / 255;
            g = (g * keep + dg * (255 - keep) + 127) / 255;
            b = (b * keep + db * (255 - keep) + 127) / 255;
            g_damask[i] = (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | 0xFF000000u;
        }
    } else {
        // Same forest-darkened motif, recoloured: keep its luminance detail, move it onto the theme base.
        const OvThemeDef *t = &g_themes[theme];
        const float base_lum = 0.299f * 0x16 + 0.587f * 0x21 + 0.114f * 0x18;
        for (int i = 0; i < n; i++) {
            uint32_t p = g_damask_src[i];
            int r = (int)(p & 0xFF), g = (int)((p >> 8) & 0xFF), b = (int)((p >> 16) & 0xFF);
            r = (r * 82 + 0x16 * 173 + 127) / 255;
            g = (g * 82 + 0x21 * 173 + 127) / 255;
            b = (b * 82 + 0x18 * 173 + 127) / 255;
            float d = 0.299f * (float)r + 0.587f * (float)g + 0.114f * (float)b - base_lum;
            int o[3];
            for (int k = 0; k < 3; k++) {
                float v = (float)t->bg_base[k] + d * t->bg_gain[k] + 0.5f;
                o[k] = v < 0.0f ? 0 : (v > 255.0f ? 255 : (int)v);
            }
            g_damask[i] = (uint32_t)o[0] | ((uint32_t)o[1] << 8) | ((uint32_t)o[2] << 16) | 0xFF000000u;
        }
    }
    g_damask_tinted_for = theme;
}

// ---------- kitty & paw-print wallpaper (themes 5, 6) ----------
static uint8_t  *g_kitty_tone = NULL;   // grayscale tone tile
static uint32_t *g_kitty = NULL;       // tinted RGBA tile
static int g_kitty_w = 0, g_kitty_h = 0;
static int g_kitty_tinted_for = -1;

static void kitty_prepare(void) {
    if (g_kitty_tone) return;
    int w = 0, h = 0, comp = 0;
    unsigned char *pix = stbi_load_from_memory(ov_bg_kitty_png, (int)ov_bg_kitty_png_len, &w, &h, &comp, 1);
    if (!pix || w <= 0 || h <= 0) {
        if (pix) stbi_image_free(pix);
        return;
    }
    g_kitty_tone = (uint8_t *)malloc((size_t)w * (size_t)h);
    g_kitty = (uint32_t *)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    if (!g_kitty_tone || !g_kitty) {
        free(g_kitty_tone);
        free(g_kitty);
        g_kitty_tone = NULL;
        g_kitty = NULL;
        stbi_image_free(pix);
        return;
    }
    memcpy(g_kitty_tone, pix, (size_t)w * (size_t)h);
    stbi_image_free(pix);
    g_kitty_w = w;
    g_kitty_h = h;
    g_kitty_tinted_for = -1;
}

// Softly tint the kitty motifs toward the theme ink over the theme base.
// Facial features are darker tones inside the motif, so they read as gentle
// engraved lines; inner ears / nose / blush are brighter and glow a little.
static void kitty_tint(int theme) {
    if (!g_kitty || !g_kitty_tone || g_kitty_tinted_for == theme) return;
    const OvThemeDef *t = &g_themes[theme];
    int n = g_kitty_w * g_kitty_h;
    for (int i = 0; i < n; i++) {
        float tone = (float)g_kitty_tone[i] / 255.0f;
        float a = tone * t->kitty_strength;
        if (a > 1.0f) a = 1.0f;
        int o[3];
        for (int k = 0; k < 3; k++) {
            float v = (float)t->bg_base[k] + ((float)t->kitty_ink[k] - (float)t->bg_base[k]) * a + 0.5f;
            o[k] = v < 0.0f ? 0 : (v > 255.0f ? 255 : (int)v);
        }
        g_kitty[i] = (uint32_t)o[0] | ((uint32_t)o[1] << 8) | ((uint32_t)o[2] << 16) | 0xFF000000u;
    }
    g_kitty_tinted_for = theme;
}

static void damask_prepare(void) {
    if (g_damask) return;
    int w = 0, h = 0, comp = 0;
    unsigned char *pix = stbi_load_from_memory(ov_bg_damask_jpg, (int)ov_bg_damask_jpg_len, &w, &h, &comp, 4);
    if (!pix || w <= 0 || h <= 0) {
        if (pix) stbi_image_free(pix);
        return;
    }
    g_damask = (uint32_t *)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    g_damask_src = (uint32_t *)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    if (!g_damask || !g_damask_src) {
        free(g_damask);
        free(g_damask_src);
        g_damask = NULL;
        g_damask_src = NULL;
        stbi_image_free(pix);
        return;
    }
    for (int i = 0; i < w * h; i++) {
        g_damask_src[i] = (uint32_t)pix[i * 4 + 0] | ((uint32_t)pix[i * 4 + 1] << 8) |
                          ((uint32_t)pix[i * 4 + 2] << 16) | 0xFF000000u;
    }
    stbi_image_free(pix);
    g_damask_w = w;
    g_damask_h = h;
    g_damask_tinted_for = -1;
    damask_tint(g_theme);
}

static void bg_apply_theme(int theme) {
    if (theme >= 0 && theme < OV_THEME_COUNT && g_themes[theme].bg_pattern == 1) {
        kitty_prepare();
        if (g_kitty) {
            kitty_tint(theme);
            return;
        }
    }
    damask_tint(theme);
}

void ov_theme_set(int idx) {
    if (idx < 0 || idx >= OV_THEME_COUNT) idx = 0;
    g_theme = idx;
    bg_apply_theme(g_theme);
}

bool ov_gfx_init(void) {
    if (g_gfx_ready) return true;
    memset(g_cache, 0, sizeof(g_cache));
    if (!stbtt_InitFont(&g_fonts[OV_FONT_REGULAR], g_font_regular, 0)) return false;
    if (!stbtt_InitFont(&g_fonts[OV_FONT_BOLD], g_font_bold, 0)) return false;
    damask_prepare();
    bg_apply_theme(g_theme);
    g_gfx_ready = true;
    return true;
}

void ov_gfx_shutdown(void) {
    if (!g_gfx_ready) return;
    free(g_damask);
    free(g_damask_src);
    g_damask = NULL;
    g_damask_src = NULL;
    g_damask_tinted_for = -1;
    g_damask_w = g_damask_h = 0;
    free(g_kitty);
    free(g_kitty_tone);
    g_kitty = NULL;
    g_kitty_tone = NULL;
    g_kitty_tinted_for = -1;
    g_kitty_w = g_kitty_h = 0;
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
    color = ov_theme_map(color);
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
    top = ov_theme_map(top);
    bot = ov_theme_map(bot);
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
    left = ov_theme_map(left);
    right = ov_theme_map(right);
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
    color = ov_theme_map(color);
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
    left = ov_theme_map(left);
    right = ov_theme_map(right);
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
    color = ov_theme_map(color);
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
    color = ov_theme_map(color);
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
    color = ov_theme_map(color);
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
    color = ov_theme_map(color);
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
    ov_fill_circle(c, x + size * 0.5f, y + size * 0.64f, size * 0.08f, ov_rgb(0x12, 0x1C, 0x15));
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
    ov_fill_rect(c, ox + 4, y + size / 2, w - 8, 2, ov_rgba(0x12, 0x1C, 0x15, 110));
    ov_fill_rect(c, ox + 4, y + size / 2 + 5, w - 11, 2, ov_rgba(0x12, 0x1C, 0x15, 110));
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
    ov_fill_circle(c, x + size * 0.5f, by + bh * 0.45f, 1.8f, ov_rgb(0x14, 0x1E, 0x16));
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
    ov_fill_rrect(c, cx + 4, y + ch + (int)(size * 0.14f), cw - 8, 4, 2.0f, ov_rgb(0x14, 0x1E, 0x16));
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
        ov_fill_rect(c, ox + 3 + i * 4, y + 4, 2, 5, ov_rgb(0x14, 0x1E, 0x16));
    }
}

static inline float ov_rrect_sdf(float px, float py, float hw, float hh, float r) {
    float qx = fabsf(px) - hw + r;
    float qy = fabsf(py) - hh + r;
    float ox = qx > 0.0f ? qx : 0.0f;
    float oy = qy > 0.0f ? qy : 0.0f;
    float m = qx > qy ? qx : qy;
    return sqrtf(ox * ox + oy * oy) + (m < 0.0f ? m : 0.0f) - r;
}

static inline uint32_t sample_rgba_bilinear(const uint32_t *src, int sw, int sh, float u, float v) {
    if (u < 0.0f) u = 0.0f;
    if (v < 0.0f) v = 0.0f;
    float x0f = floorf(u);
    float y0f = floorf(v);
    int x0 = (int)x0f;
    int y0 = (int)y0f;
    int x1 = x0 + 1 < sw ? x0 + 1 : sw - 1;
    int y1 = y0 + 1 < sh ? y0 + 1 : sh - 1;
    if (x0 >= sw) x0 = sw - 1;
    if (y0 >= sh) y0 = sh - 1;
    float fx = u - x0f;
    float fy = v - y0f;
    float w00 = (1.0f - fx) * (1.0f - fy);
    float w10 = fx * (1.0f - fy);
    float w01 = (1.0f - fx) * fy;
    float w11 = fx * fy;

    uint32_t c00 = src[y0 * sw + x0];
    uint32_t c10 = src[y0 * sw + x1];
    uint32_t c01 = src[y1 * sw + x0];
    uint32_t c11 = src[y1 * sw + x1];

    uint32_t r = (uint32_t)((c00 & 0xFFu) * w00 + (c10 & 0xFFu) * w10 + (c01 & 0xFFu) * w01 + (c11 & 0xFFu) * w11 + 0.5f);
    uint32_t g = (uint32_t)(((c00 >> 8) & 0xFFu) * w00 + ((c10 >> 8) & 0xFFu) * w10 + ((c01 >> 8) & 0xFFu) * w01 + ((c11 >> 8) & 0xFFu) * w11 + 0.5f);
    uint32_t b = (uint32_t)(((c00 >> 16) & 0xFFu) * w00 + ((c10 >> 16) & 0xFFu) * w10 + ((c01 >> 16) & 0xFFu) * w01 + ((c11 >> 16) & 0xFFu) * w11 + 0.5f);
    uint32_t a = (uint32_t)(((c00 >> 24) & 0xFFu) * w00 + ((c10 >> 24) & 0xFFu) * w10 + ((c01 >> 24) & 0xFFu) * w01 + ((c11 >> 24) & 0xFFu) * w11 + 0.5f);
    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (b > 255) b = 255;
    if (a > 255) a = 255;
    return r | (g << 8) | (b << 16) | (a << 24);
}

void ov_blit_rgba_rrect(OvCanvas *c, int dx, int dy, int dw, int dh, float r, const uint32_t *src, int sw, int sh) {
    if (!c || !c->pixels || !src || dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;
    if (r < 0.0f) r = 0.0f;
    float max_r = (dw < dh ? dw : dh) * 0.5f;
    if (r > max_r) r = max_r;

    int x0 = dx < 0 ? 0 : dx;
    int y0 = dy < 0 ? 0 : dy;
    int x1 = dx + dw > c->width ? c->width : dx + dw;
    int y1 = dy + dh > c->height ? c->height : dy + dh;
    if (x0 >= x1 || y0 >= y1) return;

    float cx = dx + dw * 0.5f;
    float cy = dy + dh * 0.5f;
    float hw = dw * 0.5f;
    float hh = dh * 0.5f;
    bool fast_1to1 = (sw == dw && sh == dh);
    float sx_scale = (float)sw / (float)dw;
    float sy_scale = (float)sh / (float)dh;

    for (int y = y0; y < y1; y++) {
        uint32_t *row = c->pixels + y * c->stride_px;
        float py = (y + 0.5f) - cy;
        float sv = (y - dy + 0.5f) * sy_scale - 0.5f;
        int sy_idx = y - dy;
        for (int x = x0; x < x1; x++) {
            uint32_t cov = 255;
            if (r > 0.0f) {
                float px = (x + 0.5f) - cx;
                float d = ov_rrect_sdf(px, py, hw, hh, r);
                if (d >= 0.5f) continue;
                if (d > -0.5f) {
                    cov = (uint32_t)((0.5f - d) * 255.0f + 0.5f);
                    if (cov == 0) continue;
                }
            }
            uint32_t spx = fast_1to1
                ? src[sy_idx * sw + (x - dx)]
                : sample_rgba_bilinear(src, sw, sh, (x - dx + 0.5f) * sx_scale - 0.5f, sv);
            uint32_t sa = (spx >> 24) & 0xFFu;
            uint32_t alpha = (sa * cov + 127) / 255;
            if (alpha == 0) continue;
            row[x] = blend_px(row[x], spx, alpha);
        }
    }
}

static void tile_blit(OvCanvas *c, const uint32_t *tile, int tw, int th) {
    for (int y = 0; y < c->height; y++) {
        const uint32_t *src = tile + (y % th) * tw;
        uint32_t *dst = c->pixels + y * c->stride_px;
        int x = 0;
        while (x < c->width) {
            int sx = x % tw;
            int n = tw - sx;
            if (n > c->width - x) n = c->width - x;
            memcpy(dst + x, src + sx, (size_t)n * sizeof(uint32_t));
            x += n;
        }
    }
}

void ov_draw_damask_bg(OvCanvas *c) {
    if (!c || !c->pixels) return;
    if (g_themes[g_theme].bg_pattern == 1 && g_kitty && g_kitty_tinted_for == g_theme &&
        g_kitty_w > 0 && g_kitty_h > 0) {
        tile_blit(c, g_kitty, g_kitty_w, g_kitty_h);
        return;
    }
    if (!g_damask || g_damask_w <= 0 || g_damask_h <= 0) {
        const OvThemeDef *t = &g_themes[g_theme];
        ov_fill_vgrad(c, 0, 0, c->width, c->height,
                      ov_rgb(t->fallback_top[0], t->fallback_top[1], t->fallback_top[2]),
                      ov_rgb(t->fallback_bot[0], t->fallback_bot[1], t->fallback_bot[2]));
        return;
    }
    tile_blit(c, g_damask, g_damask_w, g_damask_h);
}

// ---------- UI settings persistence (theme + layout) ----------
#define OV_UI_CFG_SD_DIR    "sdmc:/switch/ouncevault"
#define OV_UI_CFG_SD_PATH   "sdmc:/switch/ouncevault/ui_settings.cfg"
#define OV_UI_CFG_USER_DIR  "user:/project_spider"
#define OV_UI_CFG_USER_PATH "user:/project_spider/ui_settings.cfg"
#define OV_THEME_LEGACY_CFG "sdmc:/switch/ouncevault/theme.cfg"

static int parse_cfg_int(const char *buf, const char *key, int fallback) {
    const char *p = strstr(buf, key);
    if (!p) return fallback;
    p += strlen(key);
    while (*p == ' ' || *p == '\t') p++;
    if (*p < '0' || *p > '9') return fallback;
    return atoi(p);
}

void ov_ui_settings_load(void) {
    int th = 0;
    int ly = (int)OV_LAYOUT_CLASSIC;
    FILE *f = fopen(OV_UI_CFG_SD_PATH, "rb");
    if (!f) f = fopen(OV_UI_CFG_USER_PATH, "rb");
    bool legacy = false;
    if (!f) {
        f = fopen(OV_THEME_LEGACY_CFG, "rb");
        legacy = (f != NULL);
    }
    if (f) {
        char buf[220];
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        buf[n] = 0;
        int parsed_th = parse_cfg_int(buf, "theme=", -1);
        if (parsed_th < 0 && legacy) {
            const char *p = buf;
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
            if (*p >= '0' && *p <= '9') parsed_th = atoi(p);
        }
        if (parsed_th >= 0 && parsed_th < OV_THEME_COUNT) th = parsed_th;
        int parsed_ly = parse_cfg_int(buf, "layout=", -1);
        if (parsed_ly >= 0 && parsed_ly < OV_LAYOUT_COUNT) ly = parsed_ly;
        int parsed_bgm = parse_cfg_int(buf, "bgm_track=", -1);
        if (parsed_bgm >= 0 && parsed_bgm < OV_BGM_COUNT) ov_audio_select_saved_track(parsed_bgm);
    }
    ov_theme_set(th);
    ov_layout_set((OvUiLayout)ly);
}

bool ov_ui_settings_save(void) {
    mkdir("sdmc:/switch", 0777);
    mkdir(OV_UI_CFG_SD_DIR, 0777);
    FILE *f = fopen(OV_UI_CFG_SD_PATH, "wb");
    if (!f) {
        mkdir(OV_UI_CFG_USER_DIR, 0777);
        f = fopen(OV_UI_CFG_USER_PATH, "wb");
    }
    if (!f) return false;
    fprintf(f, "theme=%d\nlayout=%d\nbgm_track=%d\n", g_theme, (int)g_layout, ov_audio_get_track());
    return fclose(f) == 0;
}

void ov_theme_load(void) { ov_ui_settings_load(); }
bool ov_theme_save(void) { return ov_ui_settings_save(); }
