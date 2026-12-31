#include "ov_v2.h"
#include "ov_gfx.h"
#include "ov_icons.h"
#include "ov_safety.h"
#include "ov_ui.h"
#include "ov_audio.h"
#include "ov_touch.h"
#include "ov_extras.h"
#include <stdio.h>
#include <string.h>

#define C_BG_TOP    0xFF192217u /* #172219 */
#define C_BG_BOT    0xFF202C1Eu /* #1E2C20 */
#define C_CARD      0xFF202C1Eu /* #1E2C20 */
#define C_BORDER    0xFF3F523Du /* #3D523F */
#define C_CYAN      0xFF9BA86Fu /* #6FA89B slate-teal */
#define C_EMERALD   0xFF83C27Au /* #7AC283 sage */
#define C_AMBER     0xFF5AB4D9u /* #D9B45A antique gold */
#define C_ROSE      0xFF6B6BD9u /* #D96B6B terracotta */
#define C_PURPLE    0xFF7AB5C8u /* #C8B57A antique brass */
#define C_PRI       0xFFE8F3F1u /* #F1F3E8 parchment */
#define C_SEC       0xFFB0C6B7u /* #B7C6B0 sage-mist */
#define C_MUTED     0xFF7A917Eu /* #7E917A moss */

#ifdef OV_SWITCH1
static const char *TAB_NAMES[V2_TAB_COUNT] = { "USB (MTP)", "Games", "NAND .nro", "Forwarders", "Atmosphere", "Files", "Themes", "Log" };
#else
static const char *TAB_NAMES[V2_TAB_COUNT] = { "USB (MTP)", "Games", "NAND .nro", "Forwarders", "kaiHEN", "Files", "Themes", "Log" };
#endif

typedef struct {
    int x, y, w, h;
} OvLayoutRect;

static bool g_bg_banner_on = false;

static bool usb_bg_banner_active(const V2State *v) {
    if (!v || v->tab == V2_TAB_USB || !v->usb_running) return false;
    const OvMtpState *m = &v->fs.mtp;
    return m->transferring || m->stream_finalizing;
}

static OvLayoutRect get_base_content_rect(void) {
    switch (ov_layout_get()) {
    case OV_LAYOUT_CARDS: return (OvLayoutRect){ 28,  78, 1224, 564 };
    case OV_LAYOUT_RAIL:  return (OvLayoutRect){ 216, 72, 1048, 584 };
    case OV_LAYOUT_DOCK:  return (OvLayoutRect){ 24,  54, 1232, 540 };
    default:              return (OvLayoutRect){ 28,  76, 1224, 566 };
    }
}

static OvLayoutRect get_content_rect(void) {
    OvLayoutRect r = get_base_content_rect();
    if (g_bg_banner_on) {
        r.y += 44;
        r.h -= 44;
    }
    return r;
}

// Map a drawn button glyph ("A", "B", "ZL/ZR", "A / B", ...) to the key a tap injects.
static uint32_t touch_key_for_glyph(const char *b) {
    if (!strcmp(b, "A") || !strcmp(b, "A/Y") || !strcmp(b, "A / B")) return OV_KEY_A;
    if (!strcmp(b, "B")) return OV_KEY_B;
    if (!strcmp(b, "X")) return OV_KEY_X;
    if (!strcmp(b, "Y")) return OV_KEY_Y;
    if (!strcmp(b, "L")) return OV_KEY_L;
    if (!strcmp(b, "R") || !strcmp(b, "L/R")) return OV_KEY_R;
    if (!strcmp(b, "ZL")) return OV_KEY_ZL;
    if (!strcmp(b, "ZR") || !strcmp(b, "ZL/ZR")) return OV_KEY_ZR;
    if (!strcmp(b, "+")) return OV_KEY_PLUS;
    if (!strcmp(b, "-")) return OV_KEY_MINUS;
    if (!strcmp(b, "L3")) return OV_KEY_L3;
    if (!strcmp(b, "<")) return OV_KEY_LEFT;
    if (!strcmp(b, ">")) return OV_KEY_RIGHT;
    return 0;
}

static int btn(OvCanvas *c, int x, int y, const char *b, const char *label) {
    int bw = ov_text_width(OV_FONT_BOLD, 13.0f, b) + 14;
    if (bw < 24) bw = 24;
    ov_fill_rrect(c, x, y, bw, 24, 6.0f, ov_rgb(0x26, 0x37, 0x28));
    ov_stroke_rrect(c, x, y, bw, 24, 6.0f, 1.0f, ov_rgb(0x54, 0x6A, 0x4D));
    ov_draw_text_center(c, OV_FONT_BOLD, 13.0f, x + bw / 2, y + 5, C_PRI, b);
    int lw = ov_text_width(OV_FONT_REGULAR, 14.0f, label);
    ov_draw_text(c, OV_FONT_REGULAR, 14.0f, x + bw + 7, y + 4, C_SEC, label);
    // Touch: the glyph box plus its label act as one button (taller hit area for fingers).
    ov_touch_add_key(x - 4, y - 8, bw + 7 + lw + 12, 40, touch_key_for_glyph(b));
    return x + bw + 7 + lw + 18;
}

static int pill(OvCanvas *c, int right, int y, const char *label, uint32_t col) {
    int tw = ov_text_width(OV_FONT_BOLD, 13.0f, label);
    int w = tw + 22;
    ov_fill_rrect(c, right - w, y, w, 30, 15.0f, (col & 0x00FFFFFF) | 0x20000000);
    ov_stroke_rrect(c, right - w, y, w, 30, 15.0f, 1.2f, (col & 0x00FFFFFF) | 0xAA000000);
    ov_draw_text(c, OV_FONT_BOLD, 13.0f, right - w + 11, y + 7, col, label);
    return w;
}

static void card(OvCanvas *c, int x, int y, int w, int h) {
    OvUiLayout ly = ov_layout_get();
    float rad = (ly == OV_LAYOUT_CARDS) ? 16.0f : 14.0f;
    ov_fill_rrect(c, x, y, w, h, rad, C_CARD);
    ov_stroke_rrect(c, x, y, w, h, rad, (ly == OV_LAYOUT_CARDS) ? 1.2f : 1.0f, C_BORDER);
    if (ly == OV_LAYOUT_CARDS && w > 80 && h > 40) {
        ov_fill_rrect(c, x + 18, y + 1, w - 36, 2, 1.0f, ov_rgba(0x6F, 0xA8, 0x9B, 95));
    }
}

static void header(OvCanvas *c, const V2State *v) {
    OvUiLayout ly = ov_layout_get();

    if (ly == OV_LAYOUT_CLASSIC) {
        ov_icon_vault(c, 28, 14, 40, C_CYAN, C_EMERALD);
        #ifdef OV_SWITCH1
        ov_draw_text(c, OV_FONT_BOLD, 23.0f, 80, 13, C_PRI, "OunceVault NX");
#else
        ov_draw_text(c, OV_FONT_BOLD, 23.0f, 80, 13, C_PRI, "OunceVault");
#endif
        ov_draw_text(c, OV_FONT_REGULAR, 12.0f, 81, 39, C_MUTED, "v2.0.0-b6  •  Port made by CATLANTERN with Grok Bot");
        ov_draw_text(c, OV_FONT_REGULAR, 11.0f, 81, 55, C_PURPLE, "Valt edition • Stay offline, play free.");

        int sx = 446, sy = 14, sw = 806, sh = 42;
        ov_fill_rrect(c, sx, sy, sw, sh, 12.0f, C_CARD);
        ov_stroke_rrect(c, sx, sy, sw, sh, 12.0f, 1.0f, C_BORDER);
        int tw = (sw - 8) / V2_TAB_COUNT;
        for (int i = 0; i < V2_TAB_COUNT; i++) {
            int tx = sx + 4 + i * tw;
            bool act = (int)v->tab == i;
            if (act) {
                ov_fill_rrect(c, tx, sy + 4, tw - 2, sh - 8, 9.0f, ov_rgba(0x6E, 0x8F, 0x63, 70));
                ov_stroke_rrect(c, tx, sy + 4, tw - 2, sh - 8, 9.0f, 1.2f, ov_rgba(0xC8, 0xB5, 0x7A, 190));
            }
            ov_draw_text_center(c, OV_FONT_BOLD, 12.5f, tx + (tw - 2) / 2, sy + 14, act ? C_PRI : C_SEC, TAB_NAMES[i]);
            ov_touch_add(OV_HIT_TAB, tx, sy, tw - 2, sh, i, 0, 0);
        }
        ov_draw_text_right(c, OV_FONT_BOLD, 12.5f, sx - 8, sy + 14, C_MUTED, "L");
        return;
    }

    if (ly == OV_LAYOUT_CARDS) {
        // Compact elevated brand pill on left
        ov_fill_rrect(c, 28, 14, 214, 46, 14.0f, C_CARD);
        ov_stroke_rrect(c, 28, 14, 214, 46, 14.0f, 1.1f, C_BORDER);
        ov_icon_vault(c, 38, 21, 32, C_CYAN, C_EMERALD);
        ov_draw_text(c, OV_FONT_BOLD, 18.5f, 78, 19, C_PRI, "OunceVault");
        ov_draw_text(c, OV_FONT_REGULAR, 11.0f, 79, 41, C_PURPLE, "v2.0.0-b6 • Console Cards");

        // Individual rounded pill tabs
        int sx = 256, sy = 16, gap = 6;
        int tw = (1252 - sx - (V2_TAB_COUNT - 1) * gap) / V2_TAB_COUNT;
        for (int i = 0; i < V2_TAB_COUNT; i++) {
            int tx = sx + i * (tw + gap);
            bool act = (int)v->tab == i;
            ov_fill_rrect(c, tx, sy, tw, 42, 13.0f, act ? ov_rgba(0x6E, 0x8F, 0x63, 85) : C_CARD);
            ov_stroke_rrect(c, tx, sy, tw, 42, 13.0f, act ? 1.5f : 1.0f,
                            act ? ov_rgba(0xC8, 0xB5, 0x7A, 210) : C_BORDER);
            if (act) {
                ov_fill_rrect(c, tx + 22, sy + 36, tw - 44, 3, 1.5f, C_CYAN);
            }
            ov_draw_text_center(c, OV_FONT_BOLD, 12.5f, tx + tw / 2, sy + 13, act ? C_PRI : C_SEC, TAB_NAMES[i]);
            ov_touch_add(OV_HIT_TAB, tx, sy, tw, 42, i, 0, 0);
        }
        return;
    }

    if (ly == OV_LAYOUT_RAIL) {
        // Left vertical command rail (x=16, y=16, w=184, h=688)
        card(c, 16, 16, 184, 688);
        ov_icon_vault(c, 30, 28, 34, C_CYAN, C_EMERALD);
        ov_draw_text(c, OV_FONT_BOLD, 18.0f, 72, 27, C_PRI, "OunceVault");
        ov_draw_text(c, OV_FONT_REGULAR, 11.0f, 73, 49, C_PURPLE, "v2.0.0-b6 • Rail");
        ov_fill_rect(c, 28, 76, 160, 1, C_BORDER);

        for (int i = 0; i < V2_TAB_COUNT; i++) {
            int ty = 90 + i * 54;
            bool act = (int)v->tab == i;
            if (act) {
                ov_fill_rrect(c, 26, ty, 164, 46, 10.0f, ov_rgba(0x6E, 0x8F, 0x63, 75));
                ov_stroke_rrect(c, 26, ty, 164, 46, 10.0f, 1.3f, ov_rgba(0xC8, 0xB5, 0x7A, 200));
                ov_fill_rrect(c, 30, ty + 10, 4, 26, 2.0f, C_CYAN);
            } else {
                ov_fill_rrect(c, 26, ty, 164, 46, 10.0f, ov_rgba(255, 255, 255, 5));
            }
            ov_draw_text(c, OV_FONT_BOLD, 14.0f, 44, ty + 14, act ? C_PRI : C_SEC, TAB_NAMES[i]);
            ov_touch_add(OV_HIT_TAB, 24, ty, 168, 46, i, 0, 0);
        }

        // Bottom rail theme & music status chips
        ov_fill_rect(c, 28, 540, 160, 1, C_BORDER);
        ov_draw_text(c, OV_FONT_REGULAR, 11.0f, 30, 552, C_MUTED, "ACTIVE THEME [-]");
        ov_fill_rrect(c, 26, 570, 164, 34, 9.0f, ov_rgb(0x26, 0x37, 0x28));
        ov_stroke_rrect(c, 26, 570, 164, 34, 9.0f, 1.0f, C_BORDER);
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 12.5f, 36, 579, 144, C_PRI, ov_theme_name(ov_theme_get()));
        ov_touch_add_key(24, 568, 168, 38, OV_KEY_MINUS);

        char mus[40];
        snprintf(mus, sizeof(mus), "BGM [R3]: %s", ov_audio_muted() ? "OFF" : "ON");
        ov_draw_text(c, OV_FONT_BOLD, 12.0f, 30, 618, ov_audio_muted() ? C_MUTED : C_EMERALD, mus);
        ov_draw_text(c, OV_FONT_REGULAR, 11.0f, 30, 642, C_MUTED, "L / R: Switch Tabs");
        ov_draw_text(c, OV_FONT_REGULAR, 11.0f, 30, 662, C_PURPLE, "CATLANTERN • offline");

        // Top single-line telemetry strip (x=216, y=16, w=1048, h=44)
        card(c, 216, 16, 1048, 44);
        int tx = 234;
        const char *usb_s = v->usb_running ? (v->fs.mtp.session_open ? "USB-C: OPEN" : "USB-C: READY") : "USB-C: IDLE";
        ov_draw_text(c, OV_FONT_BOLD, 13.0f, tx, 30, v->usb_running ? C_EMERALD : C_MUTED, usb_s);
        tx += 126;
        char nf[24], sf[24], st1[64], st2[64];
        if (v->fs.user_info.mounted) {
            ov_format_bytes(v->fs.user_info.free_bytes, nf, sizeof(nf));
            snprintf(st1, sizeof(st1), "NAND: %s free", nf);
        } else snprintf(st1, sizeof(st1), "NAND: --");
        ov_draw_text(c, OV_FONT_BOLD, 13.0f, tx, 30, C_CYAN, st1);
        tx += 172;
        if (v->fs.sd_info.mounted) {
            ov_format_bytes(v->fs.sd_info.free_bytes, sf, sizeof(sf));
            snprintf(st2, sizeof(st2), "SD: %s free", sf);
        } else snprintf(st2, sizeof(st2), "SD: --");
        ov_draw_text(c, OV_FONT_BOLD, 13.0f, tx, 30, C_PURPLE, st2);
        tx += 156;
        ov_draw_text(c, OV_FONT_BOLD, 13.0f, tx, 30, v->nup.keys_present ? C_EMERALD : C_AMBER,
                     v->nup.keys_present ? "prod.keys: OK" : "prod.keys: --");
        ov_draw_text_right(c, OV_FONT_BOLD, 13.5f, 1244, 30, C_PRI, TAB_NAMES[v->tab]);
        return;
    }

    // OV_LAYOUT_DOCK: slim top bar (y=0..46)
    ov_fill_rect(c, 0, 0, OV_SCREEN_W, 46, ov_rgb(0x12, 0x1C, 0x15));
    ov_fill_rect(c, 0, 45, OV_SCREEN_W, 1, C_BORDER);
    ov_icon_vault(c, 24, 9, 28, C_CYAN, C_EMERALD);
    ov_draw_text(c, OV_FONT_BOLD, 18.0f, 62, 13, C_PRI, "OunceVault");
    ov_draw_text(c, OV_FONT_REGULAR, 12.0f, 178, 17, C_MUTED, "v2.0.0-b6  •  Valt edition");
    ov_fill_rrect(c, 356, 10, 120, 26, 13.0f, ov_rgba(0x6E, 0x8F, 0x63, 75));
    ov_stroke_rrect(c, 356, 10, 120, 26, 13.0f, 1.0f, ov_rgba(0xC8, 0xB5, 0x7A, 180));
    ov_draw_text_center(c, OV_FONT_BOLD, 12.5f, 416, 16, C_PRI, TAB_NAMES[v->tab]);

    char nf[24], sf[24], top_r[160];
    if (v->fs.user_info.mounted) ov_format_bytes(v->fs.user_info.free_bytes, nf, sizeof(nf));
    else snprintf(nf, sizeof(nf), "--");
    if (v->fs.sd_info.mounted) ov_format_bytes(v->fs.sd_info.free_bytes, sf, sizeof(sf));
    else snprintf(sf, sizeof(sf), "--");
    snprintf(top_r, sizeof(top_r), "NAND %s  •  SD %s  •  [-] %s  •  BGM %s",
             nf, sf, ov_theme_name(ov_theme_get()), ov_audio_muted() ? "OFF" : "ON");
    ov_draw_text_right(c, OV_FONT_REGULAR, 13.0f, 1256, 15, C_SEC, top_r);
    ov_touch_add_key(960, 4, 296, 38, OV_KEY_MINUS);
}

static void space_line_w(OvCanvas *c, int x, int y, int max_w, const char *label, const StorageInfo *si, bool sd) {
    char f[32], t[32], s[128];
    if (!si->mounted) {
        snprintf(s, sizeof(s), "%s: not mounted (0x%08X)", label, si->mount_error);
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 15.0f, x, y, max_w, C_ROSE, s);
        return;
    }
    ov_format_bytes(si->free_bytes, f, sizeof(f));
    ov_format_bytes(si->total_bytes, t, sizeof(t));
    snprintf(s, sizeof(s), "%s: %s free of %s", label, f, t);
    int tw = ov_text_width(OV_FONT_BOLD, 14.5f, s);
    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 14.5f, x, y, max_w, sd ? C_PURPLE : C_CYAN, s);
    if (si->total_bytes) {
        int bar_x = x + (tw + 18 > 320 ? tw + 18 : 320);
        if (bar_x + 90 > x + max_w) bar_x = x + tw + 14;
        int bw = (x + max_w) - bar_x;
        if (bw > 220) bw = 220;
        if (bw >= 60) {
            double used = 1.0 - (double)si->free_bytes / (double)si->total_bytes;
            if (used < 0) used = 0;
            if (used > 1) used = 1;
            ov_fill_rrect(c, bar_x, y + 5, bw, 8, 4.0f, ov_rgb(0x17, 0x22, 0x19));
            int fw = (int)(bw * used);
            if (fw > 0) ov_fill_rrect(c, bar_x, y + 5, fw, 8, 4.0f, sd ? C_PURPLE : C_CYAN);
        }
    }
}


static void progress_bar(OvCanvas *c, int x, int y, int w, int h, double frac, uint32_t col) {
    if (frac < 0) frac = 0;
    if (frac > 1) frac = 1;
    ov_fill_rrect(c, x, y, w, h, h / 2.0f, ov_rgb(0x17, 0x22, 0x19));
    int fw = (int)(w * frac);
    if (fw >= h) ov_fill_rrect(c, x, y, fw, h, h / 2.0f, col);
    else if (fw > 0) ov_fill_rect(c, x, y, fw, h, col);
}

static void draw_usb_bg_banner(OvCanvas *c, const V2State *v) {
    if (!g_bg_banner_on) return;
    const OvMtpState *m = &v->fs.mtp;
    OvLayoutRect base = get_base_content_rect();
    int bx = base.x, by = base.y, bw = base.w, bh = 36;

    bool is_stream = m->stream_finalizing ||
                     strstr(m->op_label, "STREAM") != NULL ||
                     strstr(m->active_storage, "Direct") != NULL ||
                     strstr(m->active_storage, "HOME") != NULL;
    uint32_t accent = m->stream_finalizing ? C_AMBER : (is_stream ? C_EMERALD : C_CYAN);

    ov_fill_rrect(c, bx, by, bw, bh, 10.0f, ov_rgb(0x17, 0x22, 0x19));
    ov_stroke_rrect(c, bx, by, bw, bh, 10.0f, 1.4f, (accent & 0x00FFFFFF) | 0xCC000000);

    // Left badge: STREAM or USB
    const char *badge = is_stream ? "STREAM" : "USB";
    int badge_w = is_stream ? 70 : 48;
    int badge_x = bx + 10;
    ov_fill_rrect(c, badge_x, by + 7, badge_w, 22, 7.0f, (accent & 0x00FFFFFF) | 0x28000000);
    ov_stroke_rrect(c, badge_x, by + 7, badge_w, 22, 7.0f, 1.0f, (accent & 0x00FFFFFF) | 0xBB000000);
    ov_draw_text_center(c, OV_FONT_BOLD, 11.5f, badge_x + badge_w / 2, by + 11, accent, badge);

    // Right-side tappable pills: [Y] Arcade and USB
    int usb_w = 54, usb_h = 24;
    int usb_x = bx + bw - 8 - usb_w;
    int usb_y = by + 6;
    ov_fill_rrect(c, usb_x, usb_y, usb_w, usb_h, 8.0f, (C_CYAN & 0x00FFFFFF) | 0x22000000);
    ov_stroke_rrect(c, usb_x, usb_y, usb_w, usb_h, 8.0f, 1.1f, (C_CYAN & 0x00FFFFFF) | 0xBB000000);
    ov_draw_text_center(c, OV_FONT_BOLD, 11.5f, usb_x + usb_w / 2, usb_y + 5, C_CYAN, "USB");
    ov_touch_add(OV_HIT_TAB, usb_x - 2, by, usb_w + 6, bh, V2_TAB_USB, 0, 0);

    int arc_w = 104, arc_h = 24;
    int arc_x = usb_x - 8 - arc_w;
    int arc_y = by + 6;
    ov_fill_rrect(c, arc_x, arc_y, arc_w, arc_h, 8.0f, (C_EMERALD & 0x00FFFFFF) | 0x2E000000);
    ov_stroke_rrect(c, arc_x, arc_y, arc_w, arc_h, 8.0f, 1.2f, C_EMERALD);
    ov_draw_text_center(c, OV_FONT_BOLD, 11.5f, arc_x + arc_w / 2, arc_y + 5, C_PRI, "[Y] Arcade");
    ov_touch_add_key(arc_x - 2, by, arc_w + 4, bh, OV_KEY_Y);

    // Stats string
    double frac = 0.0;
    char stats[96];
    if (m->stream_finalizing && m->file_bytes_total == 0) {
        frac = 1.0;
        snprintf(stats, sizeof(stats), "Finalizing HOME...");
    } else if (m->file_bytes_total > 0) {
        frac = (double)m->file_bytes_done / (double)m->file_bytes_total;
        if (frac < 0.0) frac = 0.0;
        if (frac > 1.0) frac = 1.0;
        snprintf(stats, sizeof(stats), "%.1f%%  •  %.1f MB/s", frac * 100.0, m->speed_mbps);
    } else {
        frac = 1.0;
        char bsz[32];
        ov_format_bytes(m->file_bytes_done, bsz, sizeof(bsz));
        snprintf(stats, sizeof(stats), "%s  •  %.1f MB/s", bsz, m->speed_mbps);
    }
    int stats_w = ov_text_width(OV_FONT_BOLD, 12.5f, stats);
    int stats_right = arc_x - 12;
    ov_draw_text_right(c, OV_FONT_BOLD, 12.5f, stats_right, by + 10, C_PRI, stats);

    // Animated progress bar
    int bar_w = (bw >= 1150) ? 184 : 146;
    int bar_h = 10;
    int bar_x = stats_right - stats_w - 14 - bar_w;
    int bar_y = by + (bh - bar_h) / 2;
    progress_bar(c, bar_x, bar_y, bar_w, bar_h, frac, accent);
    int fw = (int)(bar_w * frac);
    if (fw > 24) {
        int shim_w = 22;
        int span = fw - shim_w;
        int sx = bar_x + (span > 0 ? (int)((v->frame_counter * 3u) % (unsigned)span) : 0);
        ov_fill_rrect(c, sx, bar_y + 1, shim_w, bar_h - 2, 4.0f, ov_rgba(255, 255, 255, 58));
    }

    // Filename (basename preferred for readability)
    const char *fname = m->current_file[0] ? m->current_file : m->status_text;
    const char *slash = strrchr(fname, '/');
    if (slash && slash[1]) fname = slash + 1;
    int name_x = badge_x + badge_w + 12;
    int name_w = bar_x - name_x - 14;
    if (name_w > 40) {
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 13.5f, name_x, by + 9, name_w, C_PRI, fname);
    }
}

// ---------------- USB ----------------
static void draw_usb(OvCanvas *c, const V2State *v) {
    const OvMtpState *m = &v->fs.mtp;
    OvLayoutRect cr = get_content_rect();
    int top_h = (cr.h >= 560) ? 108 : 98;
    int mid_y = cr.y + top_h + 12;
    int mid_h = (cr.h >= 560) ? 148 : 138;
    int bot_y = mid_y + mid_h + 12;
    int bot_h = (cr.y + cr.h) - bot_y;
    int hw = (cr.w - 16) / 2;

    card(c, cr.x, cr.y, cr.w, top_h);
    ov_icon_usb(c, cr.x + 22, cr.y + (top_h - 56) / 2, 56, v->usb_running ? C_EMERALD : C_MUTED);
    const char *status;
    uint32_t col;
    if (v->usb_failed) { status = "MTP responder failed to start"; col = C_ROSE; }
    else if (!v->usb_running) { status = "MTP stopped"; col = C_MUTED; }
    else if (m->has_error) { status = m->status_text; col = C_ROSE; }
    else if (m->stream_finalizing) { status = m->status_text; col = C_AMBER; }
    else if (m->transferring) { status = m->status_text; col = C_CYAN; }
    else if (m->stream_done_ok && m->status_text[0]) { status = m->status_text; col = C_EMERALD; }
    else if (m->session_open) { status = "Connected to OpenMTP"; col = C_EMERALD; }
    else { status = "MTP Ready — plug USB-C into Mac and open OpenMTP"; col = C_EMERALD; }
    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 22.0f, cr.x + 98, cr.y + 16, cr.w - 310, col, status);
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.5f, cr.x + 98, cr.y + 52, cr.w - 130, C_SEC,
                 "Native USB MTP responder (VID 057E / PID 201D), direct stream + file transfer");
    if (v->usb_running) pill(c, cr.x + cr.w - 22, cr.y + 16, m->session_open ? "USB SESSION OPEN" : "WAITING FOR USB", m->session_open ? C_EMERALD : C_AMBER);
    {
        int aw = 148, ah = 30;
        int ax = cr.x + cr.w - 22 - aw;
        int ay = cr.y + top_h - ah - 12;
        ov_fill_rrect(c, ax, ay, aw, ah, 15.0f, ov_rgba(0x7A, 0xC2, 0x83, 42));
        ov_stroke_rrect(c, ax, ay, aw, ah, 15.0f, 1.3f, C_EMERALD);
        ov_draw_text_center(c, OV_FONT_BOLD, 12.5f, ax + aw / 2, ay + 7, C_EMERALD, "Arcade [L3]");
        ov_touch_add_key(ax, ay, aw, ah, OV_KEY_L3);
    }

    card(c, cr.x, mid_y, hw, mid_h);
    ov_draw_text(c, OV_FONT_BOLD, 18.0f, cr.x + 22, mid_y + 14, C_PRI, "1: Project Spider (NAND)");
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, cr.x + 22, mid_y + 42, hw - 44, C_SEC, "Sandboxed to user:/project_spider/ only");
    ov_draw_text(c, OV_FONT_BOLD, 14.5f, cr.x + 22, mid_y + 70, m->user_exposed && v->usb_running ? C_EMERALD : C_MUTED,
                 m->user_exposed && v->usb_running ? "Exposed over USB" : "Not exposed");
    space_line_w(c, cr.x + 22, mid_y + 100, hw - 44, "USER", &v->fs.user_info, false);

    int rx = cr.x + hw + 16;
    card(c, rx, mid_y, cr.w - hw - 16, mid_h);
    ov_draw_text(c, OV_FONT_BOLD, 18.0f, rx + 22, mid_y + 14, C_PRI, "2: SD Card");
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, rx + 22, mid_y + 42, hw - 44, C_SEC, "sdmc:/ (whole microSD card)");
    ov_draw_text(c, OV_FONT_BOLD, 14.5f, rx + 22, mid_y + 70, m->sd_exposed && v->usb_running ? C_EMERALD : C_MUTED,
                 m->sd_exposed && v->usb_running ? "Exposed over USB" : "Not exposed");
    space_line_w(c, rx + 22, mid_y + 100, hw - 44, "SD", &v->fs.sd_info, true);

    card(c, cr.x, bot_y, cr.w, bot_h);
    ov_draw_text(c, OV_FONT_BOLD, 18.0f, cr.x + 22, bot_y + 14, C_PRI, "Transfer");
    if (m->transferring || m->stream_finalizing || m->file_bytes_done || m->file_bytes_total) {
        char s[320];
        snprintf(s, sizeof(s), "%s  %s", m->op_label, m->active_storage);
        ov_draw_text(c, OV_FONT_BOLD, 15.0f, cr.x + 22, bot_y + 46, m->stream_finalizing ? C_AMBER : C_CYAN, s);
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 15.0f, cr.x + 22, bot_y + 72, cr.w - 48, C_PRI, m->current_file);
        char a[32], b[32];
        ov_format_bytes(m->file_bytes_done, a, sizeof(a));
        if (m->file_bytes_total > 0) {
            double frac = (double)m->file_bytes_done / (double)m->file_bytes_total;
            progress_bar(c, cr.x + 22, bot_y + 102, cr.w - 44, 16, frac, m->stream_finalizing ? C_AMBER : ov_rgb(0x85, 0xA8, 0x76));
            ov_format_bytes(m->file_bytes_total, b, sizeof(b));
            snprintf(s, sizeof(s), "%s / %s   •   %.1f%%   •   %.1f MB/s", a, b, frac * 100.0, m->speed_mbps);
        } else {
            progress_bar(c, cr.x + 22, bot_y + 102, cr.w - 44, 16, 1.0, C_CYAN);
            snprintf(s, sizeof(s), "%s received   •   %.1f MB/s", a, m->speed_mbps);
        }
        ov_draw_text(c, OV_FONT_REGULAR, 15.0f, cr.x + 22, bot_y + 128, C_SEC, s);
    } else {
        ov_draw_text(c, OV_FONT_REGULAR, 15.0f, cr.x + 22, bot_y + 46, C_MUTED, "No transfer yet.");
    }
    char s[160], tot[32];
    ov_format_bytes(m->session_bytes, tot, sizeof(tot));
    snprintf(s, sizeof(s), "Session: %u files  •  %s", m->files_transferred, tot);
    ov_draw_text(c, OV_FONT_REGULAR, 15.0f, cr.x + 22, bot_y + 162, C_SEC, s);
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.5f, cr.x + 22, bot_y + 194, cr.w - 48, C_MUTED,
                 "USB-C MTP stays active in background across all tabs. Press + to exit cleanly.");
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.5f, cr.x + 22, bot_y + 220, cr.w - 460, C_MUTED,
                 "Files in 1: Project Spider land in user:/project_spider/ — put .nro in apps/ for NAND Launcher.");
    {
        bool streaming = v->usb_running && (m->transferring || m->stream_finalizing);
        bool on = v->usb_root_user_on;
        int rw = (cr.w >= 1150) ? 420 : 360;
        int rx_btn = cr.x + cr.w - 22 - rw;
        int ry_btn = bot_y + bot_h - 72;
        if (ry_btn < bot_y + 154) ry_btn = bot_y + 154;
        if (streaming) {
            ov_fill_rrect(c, rx_btn, ry_btn, rw, 38, 10.0f, ov_rgba(0x7A, 0xC2, 0x83, 62));
            ov_stroke_rrect(c, rx_btn, ry_btn, rw, 38, 10.0f, 1.6f, C_EMERALD);
            ov_draw_text_center(c, OV_FONT_BOLD, 14.5f, rx_btn + rw / 2, ry_btn + 10, C_PRI,
                                "Play Arcade [Y]  —  5 Mini-Games!");
            ov_touch_add_key(rx_btn, ry_btn, rw, 38, OV_KEY_Y);
            ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.5f, rx_btn, ry_btn + 42, rw, C_EMERALD,
                                  "Play while USB-C stream installs at 100% speed");
        } else {
            ov_fill_rrect(c, rx_btn, ry_btn, rw, 36, 8.0f, on ? ov_rgba(0xD9, 0xB4, 0x5A, 55) : ov_rgb(0x26, 0x37, 0x28));
            ov_draw_text_center(c, OV_FONT_BOLD, 13.5f, rx_btn + rw / 2, ry_btn + 9, on ? C_AMBER : C_SEC,
                                on ? "Y  Root USER NAND over USB: ON" : "Y  Root USER NAND over USB: OFF");
            ov_touch_add_key(rx_btn, ry_btn, rw, 36, OV_KEY_Y);
            if (on && m->root_user_exposed && v->usb_running) {
                ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.5f, rx_btn, ry_btn + 41, rw, C_AMBER, "5: Root USER NAND (user:/) exposed");
            } else {
                ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.5f, rx_btn, ry_btn + 41, rw, C_MUTED, "5: Root USER NAND stays hidden until Y");
            }
        }
    }
}

// ---------------- generic list ----------------
#define LIST_ROWS 8
#define ROW_H 54

static void list_frame(OvCanvas *c, int x, int y, int w, int h) { card(c, x, y, w, h); }

// ---------------- NAND Launcher ----------------
static void draw_launcher(OvCanvas *c, const V2State *v) {
    OvLayoutRect cr = get_content_rect();
    int top_h = 64;
    card(c, cr.x, cr.y, cr.w, top_h);
    ov_draw_text(c, OV_FONT_BOLD, 17.0f, cr.x + 20, cr.y + 8, C_PRI, "NAND Launcher   •   " OV_APPS_DIR "/");
    char s[200], f[32];
    ov_format_bytes(v->fs.sd_info.free_bytes, f, sizeof(f));
    snprintf(s, sizeof(s), "%d .nro found   •   SD free: %s   •   run slot: " OV_RUN_SLOT, v->apps.count, f);
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.5f, cr.x + 20, cr.y + 35, cr.w - 260, C_SEC, s);
    if (!v->nextload_supported) pill(c, cr.x + cr.w - 22, cr.y + 18, "NEXT-LOAD NOT SUPPORTED", C_ROSE);

    int dw_calc = (cr.w >= 1150) ? 448 : 346;
    int lx = cr.x, ly = cr.y + top_h + 12, lw = cr.w - dw_calc - 16, lh = cr.h - top_h - 12;
    list_frame(c, lx, ly, lw, lh);
    ov_touch_add(OV_HIT_SCROLL, lx, ly, lw, lh, ROW_H, OV_LIST_APPS, 0);
    if (!v->apps.user_mounted) {
        ov_draw_text_center(c, OV_FONT_BOLD, 18.0f, lx + lw / 2, ly + 200, C_ROSE, "USER partition (NAND) is not mounted");
    } else if (v->apps.count == 0) {
        ov_draw_text_center(c, OV_FONT_BOLD, 18.0f, lx + lw / 2, ly + 180, C_SEC, "No .nro in " OV_APPS_DIR "/");
        ov_draw_text_center(c, OV_FONT_REGULAR, 14.5f, lx + lw / 2, ly + 212, C_MUTED, "Copy .nro files there via USB (OpenMTP) → 1: Project Spider (NAND) → apps");
    }
    int app_step = (lh >= 456) ? ROW_H : 49;
    int app_rows = (lh - 20) / app_step;
    if (app_rows > LIST_ROWS) app_rows = LIST_ROWS;
    if (app_rows < 5) app_rows = 5;
    for (int r = 0; r < app_rows; r++) {
        int i = v->app_scroll + r;
        if (i >= v->apps.count) break;
        const OvApp *a = &v->apps.apps[i];
        int ry = ly + 12 + r * app_step;
        bool sel = i == v->app_sel;
        ov_touch_add(OV_HIT_ROW, lx + 8, ry, lw - 16, app_step - 6, i, OV_LIST_APPS, 0);
        if (sel) {
            ov_fill_rrect(c, lx + 8, ry, lw - 16, app_step - 6, 9.0f, ov_rgb(0x2C, 0x40, 0x2E));
            ov_stroke_rrect(c, lx + 8, ry, lw - 16, app_step - 6, 9.0f, 1.2f, ov_rgba(0x85, 0xA8, 0x76, 180));
        }
        if (a->valid_nro) ov_icon_file(c, lx + 22, ry + 10, 28, C_CYAN, C_SEC);
        else ov_icon_file(c, lx + 22, ry + 10, 28, C_ROSE, C_SEC);
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 16.0f, lx + 62, ry + 5, lw - 180, a->valid_nro ? C_PRI : C_ROSE, a->title);
        char sub[520];
        snprintf(sub, sizeof(sub), "%s%s%s", a->rel, a->author[0] ? "  •  " : "", a->author);
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.5f, lx + 62, ry + 27, lw - 160, C_MUTED, sub);
        char sz[32];
        ov_format_bytes(a->size, sz, sizeof(sz));
        ov_draw_text_right(c, OV_FONT_BOLD, 14.0f, lx + lw - 24, ry + 14, C_SEC, sz);
    }
    if (v->apps.count > LIST_ROWS) {
        char s2[32];
        snprintf(s2, sizeof(s2), "%d / %d", v->app_sel + 1, v->apps.count);
        ov_draw_text_right(c, OV_FONT_REGULAR, 12.5f, lx + lw - 16, ly + lh - 20, C_MUTED, s2);
    }

    int dx = lx + lw + 16, dw = dw_calc;
    card(c, dx, ly, dw, lh);
    ov_draw_text(c, OV_FONT_BOLD, 17.0f, dx + 22, ly + 16, C_PRI, "Selected app");
    if (v->apps.count > 0 && v->app_sel < v->apps.count) {
        const OvApp *a = &v->apps.apps[v->app_sel];
        int y = ly + 54;
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 19.0f, dx + 22, y, dw - 44, C_CYAN, a->title); y += 36;
        char s3[600], sz[32];
        ov_format_bytes(a->size, sz, sizeof(sz));
        snprintf(s3, sizeof(s3), "Author: %s", a->author[0] ? a->author : "—");
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, dx + 22, y, dw - 44, C_SEC, s3); y += 24;
        snprintf(s3, sizeof(s3), "Version: %s", a->version[0] ? a->version : "—");
        ov_draw_text(c, OV_FONT_REGULAR, 14.0f, dx + 22, y, C_SEC, s3); y += 24;
        snprintf(s3, sizeof(s3), "Size: %s (%llu bytes)", sz, (unsigned long long)a->size);
        ov_draw_text(c, OV_FONT_REGULAR, 14.0f, dx + 22, y, C_SEC, s3); y += 24;
        snprintf(s3, sizeof(s3), "NRO0: %s%s", a->valid_nro ? "valid" : "INVALID", a->has_nacp ? "  •  NACP present" : "");
        ov_draw_text(c, OV_FONT_REGULAR, 14.0f, dx + 22, y, a->valid_nro ? C_EMERALD : C_ROSE, s3); y += 30;
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.5f, dx + 22, y, dw - 44, C_MUTED, a->path); y += 40;
        ov_draw_text(c, OV_FONT_BOLD, 14.5f, dx + 22, y, C_PRI, "A: copy to SD run slot and launch"); y += 26;
        ov_draw_text(c, OV_FONT_REGULAR, 13.0f, dx + 22, y, C_MUTED, "The .nro on NAND stays untouched."); y += 22;
        ov_draw_text(c, OV_FONT_REGULAR, 13.0f, dx + 22, y, C_MUTED, "Only " OV_RUN_SLOT " is written on SD.");
    } else {
        ov_draw_text(c, OV_FONT_REGULAR, 14.0f, dx + 22, ly + 54, C_MUTED, "Nothing selected.");
    }
}

// ---------------- Files ----------------
// ---------------- tab 1: NAND .nup Installer & HOME Titles ----------------
static void draw_nup(OvCanvas *c, const V2State *v) {
    const OvNupState *ns = &v->nup;
    bool has_recovery = (ns->incomplete_count > 0 || ns->journal_pending);
    OvLayoutRect cr = get_content_rect();
    int top_h = 62;

    // Top status strip card: NAND free space + sig plugin badge + 3-way sub-view toggle
    card(c, cr.x, cr.y, cr.w, top_h);
    int tog_w = (cr.w >= 1150) ? 500 : 412;
    int tog_x = cr.x + cr.w - 18 - tog_w;
    int tog_y = cr.y + 12, tog_h = 38;
    space_line_w(c, cr.x + 20, cr.y + 10, tog_x - cr.x - 32, "Internal NAND", &v->fs.user_info, false);

    uint32_t sig_col = C_EMERALD;
    if (ns->sig_status == OV_SIG_NEED_DEPLOY || ns->sig_status == OV_SIG_NEED_RESTART) sig_col = C_AMBER;
    else if (ns->sig_status == OV_SIG_OUTDATED || ns->sig_status == OV_SIG_OLD_HEN) sig_col = C_ROSE;
    else if (ns->sig_status == OV_SIG_UNKNOWN) sig_col = C_MUTED;
    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 13.0f, cr.x + 20, cr.y + 36, tog_x - cr.x - 32, sig_col, ns->sig_label[0] ? ns->sig_label : "Checking kaiHEN sig plugin...");
    ov_fill_rrect(c, tog_x, tog_y, tog_w, tog_h, 10.0f, ov_rgb(0x17, 0x22, 0x19));
    ov_stroke_rrect(c, tog_x, tog_y, tog_w, tog_h, 10.0f, 1.0f, C_BORDER);
    int hw = (tog_w - 6) / 3;
    char l1[40], l2[40], l3[40];
    snprintf(l1, sizeof(l1), "Dumps (%d)", ns->count);
    snprintf(l2, sizeof(l2), "HOME (%d)", ns->home_count);
    int inc_total = ns->incomplete_count + (ns->journal_pending ? 1 : 0);
    snprintf(l3, sizeof(l3), "Incomplete (%d)", inc_total);
    const char *lbls[3] = { l1, l2, l3 };
    for (int k = 0; k < 3; k++) {
        bool act = ((int)ns->view_mode == k);
        int bx = tog_x + 3 + k * hw;
        uint32_t ac = (k == 0) ? C_CYAN : ((k == 1) ? C_EMERALD : (has_recovery ? C_AMBER : C_SEC));
        if (act) {
            ov_fill_rrect(c, bx, tog_y + 3, hw - 2, tog_h - 6, 8.0f, (ac & 0x00FFFFFF) | 0x28000000);
            ov_stroke_rrect(c, bx, tog_y + 3, hw - 2, tog_h - 6, 8.0f, 1.2f, (ac & 0x00FFFFFF) | 0xAA000000);
        }
        uint32_t tc = act ? C_PRI : ((k == 2 && has_recovery) ? C_AMBER : C_SEC);
        ov_draw_text_center(c, OV_FONT_BOLD, 13.5f, bx + (hw - 2) / 2, tog_y + 11, tc, lbls[k]);
        ov_touch_add(OV_HIT_SUBTAB, bx, tog_y, hw - 2, tog_h, k, OV_SUB_GAMES, 0);
    }

    // Main content card (in Console Cards mode, split with a right-side Quick-Action Inspector!)
    bool cards_insp = (ov_layout_get() == OV_LAYOUT_CARDS &&
                       (ns->view_mode == OV_NUP_VIEW_DUMPS || ns->view_mode == OV_NUP_VIEW_HOME));
    int insp_w = cards_insp ? 276 : 0;
    int lx = cr.x, ly = cr.y + top_h + 12;
    int lw = cards_insp ? (cr.w - insp_w - 14) : cr.w;
    int lh = cr.h - top_h - 12;
    int nup_step = (lh >= 478) ? 70 : 66;
    card(c, lx, ly, lw, lh);

    if (cards_insp) {
        int ix = lx + lw + 14;
        card(c, ix, ly, insp_w, lh);
        ov_draw_text(c, OV_FONT_BOLD, 14.5f, ix + 18, ly + 15, C_PURPLE, "QUICK INSPECTOR");
        ov_fill_rect(c, ix + 18, ly + 40, insp_w - 36, 1, C_BORDER);
        if (ns->view_mode == OV_NUP_VIEW_DUMPS && ns->count > 0 && v->nup_sel >= 0 && v->nup_sel < ns->count) {
            const OvNupItem *sel_it = &ns->items[v->nup_sel];
            int iw = 0, ih = 0;
            const uint32_t *ic = ov_icons_lookup_dump(sel_it->path, &iw, &ih);
            if (ic) {
                ov_blit_rgba_rrect(c, ix + 18, ly + 52, 64, 64, 12.0f, ic, iw, ih);
                ov_stroke_rrect(c, ix + 18, ly + 52, 64, 64, 12.0f, 1.2f, C_CYAN);
            } else {
                ov_fill_rrect(c, ix + 18, ly + 52, 64, 64, 12.0f, ov_rgb(0x26, 0x37, 0x28));
                ov_draw_text_center(c, OV_FONT_BOLD, 14.0f, ix + 50, ly + 76, C_CYAN, sel_it->fmt_label[0] ? sel_it->fmt_label : "DUMP");
            }
            ov_draw_text_ellipsis(c, OV_FONT_BOLD, 15.0f, ix + 92, ly + 56, insp_w - 108, C_PRI, sel_it->name);
            char sz[32], tid[32];
            ov_format_bytes(sel_it->size, sz, sizeof(sz));
            snprintf(tid, sizeof(tid), "%016llX", (unsigned long long)sel_it->title_id);
            ov_draw_text(c, OV_FONT_REGULAR, 12.5f, ix + 92, ly + 82, C_SEC, sz);
            ov_draw_text(c, OV_FONT_REGULAR, 11.5f, ix + 92, ly + 101, C_MUTED, tid);

            ov_draw_text(c, OV_FONT_REGULAR, 12.0f, ix + 18, ly + 134, C_MUTED, "SOURCE");
            ov_draw_text(c, OV_FONT_BOLD, 13.0f, ix + 18, ly + 152, sel_it->on_sd ? C_PURPLE : C_CYAN,
                         sel_it->on_sd ? "SD Card (sdmc:/)" : "Internal NAND");
            ov_draw_text(c, OV_FONT_REGULAR, 12.0f, ix + 18, ly + 182, C_MUTED, "STATUS");
            ov_draw_text(c, OV_FONT_BOLD, 13.0f, ix + 18, ly + 200,
                         !sel_it->valid ? C_ROSE : (sel_it->keys_missing ? C_AMBER : C_EMERALD),
                         !sel_it->valid ? "Corrupted / Invalid" : (sel_it->keys_missing ? "Needs prod.keys" : "Ready to Install"));

            int by = ly + 250;
            ov_fill_rrect(c, ix + 18, by, insp_w - 36, 40, 10.0f, ov_rgba(0x7A, 0xC2, 0x83, 45));
            ov_stroke_rrect(c, ix + 18, by, insp_w - 36, 40, 10.0f, 1.3f, C_EMERALD);
            ov_draw_text_center(c, OV_FONT_BOLD, 14.0f, ix + insp_w / 2, by + 12, C_PRI, "[A]  Install Game");
            ov_touch_add_key(ix + 18, by, insp_w - 36, 40, OV_KEY_A);

            by += 50;
            ov_fill_rrect(c, ix + 18, by, insp_w - 36, 38, 10.0f, ov_rgb(0x26, 0x37, 0x28));
            ov_stroke_rrect(c, ix + 18, by, insp_w - 36, 38, 10.0f, 1.0f, C_BORDER);
            ov_draw_text_center(c, OV_FONT_BOLD, 13.5f, ix + insp_w / 2, by + 11, C_CYAN, sel_it->queued ? "[ZR]  Remove from Queue" : "[ZR]  Add to Queue");
            ov_touch_add_key(ix + 18, by, insp_w - 36, 38, OV_KEY_ZR);

            by += 48;
            ov_fill_rrect(c, ix + 18, by, insp_w - 36, 38, 10.0f, ov_rgb(0x26, 0x37, 0x28));
            ov_stroke_rrect(c, ix + 18, by, insp_w - 36, 38, 10.0f, 1.0f, C_BORDER);
            ov_draw_text_center(c, OV_FONT_BOLD, 13.5f, ix + insp_w / 2, by + 11, C_SEC, "[Y]  Rescan Dumps");
            ov_touch_add_key(ix + 18, by, insp_w - 36, 38, OV_KEY_Y);

            by += 48;
            ov_fill_rrect(c, ix + 18, by, insp_w - 36, 38, 10.0f, ov_rgb(0x26, 0x37, 0x28));
            ov_stroke_rrect(c, ix + 18, by, insp_w - 36, 38, 10.0f, 1.0f, C_BORDER);
            ov_draw_text_center(c, OV_FONT_BOLD, 13.5f, ix + insp_w / 2, by + 11, C_AMBER, "[ZL]  Sig Plugin");
            ov_touch_add_key(ix + 18, by, insp_w - 36, 38, OV_KEY_ZL);
        } else if (ns->view_mode == OV_NUP_VIEW_HOME && ns->home_count > 0 && v->home_sel >= 0 && v->home_sel < ns->home_count) {
            const OvHomeTitle *ht = &ns->home[v->home_sel];
            ov_draw_text_ellipsis(c, OV_FONT_BOLD, 15.5f, ix + 18, ly + 56, insp_w - 36, C_PRI, ht->name);
            char sz[32], tid[32];
            ov_format_bytes(ht->bytes, sz, sizeof(sz));
            snprintf(tid, sizeof(tid), "TID %016llX", (unsigned long long)ht->app_id);
            ov_draw_text(c, OV_FONT_REGULAR, 12.5f, ix + 18, ly + 86, C_SEC, sz);
            ov_draw_text(c, OV_FONT_REGULAR, 11.5f, ix + 18, ly + 108, C_MUTED, tid);
            ov_draw_text(c, OV_FONT_BOLD, 13.0f, ix + 18, ly + 136, ht->on_nand ? C_CYAN : C_PURPLE,
                         ht->on_nand ? "Location: Internal NAND" : "Location: SD Card");

            int by = ly + 200;
            ov_fill_rrect(c, ix + 18, by, insp_w - 36, 38, 10.0f, ov_rgb(0x26, 0x37, 0x28));
            ov_stroke_rrect(c, ix + 18, by, insp_w - 36, 38, 10.0f, 1.0f, C_EMERALD);
            ov_draw_text_center(c, OV_FONT_BOLD, 13.5f, ix + insp_w / 2, by + 11, C_PRI, "[A]  Repair Title");
            ov_touch_add_key(ix + 18, by, insp_w - 36, 38, OV_KEY_A);

            by += 48;
            ov_fill_rrect(c, ix + 18, by, insp_w - 36, 38, 10.0f, ov_rgb(0x26, 0x37, 0x28));
            ov_stroke_rrect(c, ix + 18, by, insp_w - 36, 38, 10.0f, 1.0f, C_BORDER);
            ov_draw_text_center(c, OV_FONT_BOLD, 13.5f, ix + insp_w / 2, by + 11, C_CYAN, "[B]  Custom Cover");
            ov_touch_add_key(ix + 18, by, insp_w - 36, 38, OV_KEY_B);

            by += 48;
            ov_fill_rrect(c, ix + 18, by, insp_w - 36, 38, 10.0f, ov_rgb(0x26, 0x37, 0x28));
            ov_stroke_rrect(c, ix + 18, by, insp_w - 36, 38, 10.0f, 1.0f, C_BORDER);
            ov_draw_text_center(c, OV_FONT_BOLD, 13.5f, ix + insp_w / 2, by + 11, C_PURPLE, "[ZR]  Save Data");
            ov_touch_add_key(ix + 18, by, insp_w - 36, 38, OV_KEY_ZR);

            by += 48;
            ov_fill_rrect(c, ix + 18, by, insp_w - 36, 38, 10.0f, ov_rgb(0x26, 0x37, 0x28));
            ov_stroke_rrect(c, ix + 18, by, insp_w - 36, 38, 10.0f, 1.0f, C_ROSE);
            ov_draw_text_center(c, OV_FONT_BOLD, 13.5f, ix + insp_w / 2, by + 11, C_ROSE, "[Y]  Remove Title");
            ov_touch_add_key(ix + 18, by, insp_w - 36, 38, OV_KEY_Y);

            by += 48;
            ov_fill_rrect(c, ix + 18, by, insp_w - 36, 38, 10.0f, ov_rgb(0x26, 0x37, 0x28));
            ov_stroke_rrect(c, ix + 18, by, insp_w - 36, 38, 10.0f, 1.0f, C_AMBER);
            ov_draw_text_center(c, OV_FONT_BOLD, 13.5f, ix + insp_w / 2, by + 11, C_AMBER, "[L3]  Extras Finder");
            ov_touch_add_key(ix + 18, by, insp_w - 36, 38, OV_KEY_L3);
        } else {
            ov_draw_text_center(c, OV_FONT_REGULAR, 13.5f, ix + insp_w / 2, ly + 180, C_MUTED, "Select an item");
        }
    }

    if (ns->view_mode == OV_NUP_VIEW_DUMPS) {
        // ---- Game dumps list (NAND user:/project_spider/ + SD card sdmc:/) (.nup / .nsp / .nsz / .xci / .xcz) ----
        {
            int n_sd = 0;
            for (int k = 0; k < ns->count; k++) if (ns->items[k].on_sd) n_sd++;
            char hd[128];
            snprintf(hd, sizeof(hd), "Game Dumps  •  NAND user:/project_spider/ (%d)  +  SD card sdmc:/ (%d)",
                     ns->count - n_sd, n_sd);
            ov_draw_text(c, OV_FONT_BOLD, 16.0f, lx + 20, ly + 15, C_PRI, hd);
        }
        if (has_recovery) {
            ov_draw_text_right(c, OV_FONT_BOLD, 13.0f, lx + lw - 20, ly + 17, C_AMBER,
                               "Incomplete operation detected — press ZR to review & clean up");
        } else {
            // Target pill (tap = toggle), also toggled with L3 (left stick click).
            const char *tl = v->install_to_sd ? "Target: SD Card (HOME)" : "Target: NAND (HOME)";
            uint32_t tc = v->install_to_sd ? C_CYAN : C_EMERALD;
            int tw = ov_text_width(OV_FONT_BOLD, 13.0f, tl) + 22;
            int tx = lx + lw - 20 - tw;
            ov_fill_rrect(c, tx, ly + 9, tw, 30, 15.0f, (tc & 0x00FFFFFF) | 0x20000000);
            ov_stroke_rrect(c, tx, ly + 9, tw, 30, 15.0f, 1.2f, (tc & 0x00FFFFFF) | 0xAA000000);
            ov_draw_text(c, OV_FONT_BOLD, 13.0f, tx + 11, ly + 16, tc, tl);
            ov_touch_add(OV_HIT_TARGET, tx - 4, ly + 4, tw + 8, 40, 0, 0, 0);
            const char *hint = "[L3]";
            int hw2 = ov_text_width(OV_FONT_BOLD, 13.0f, hint);
            ov_draw_text(c, OV_FONT_BOLD, 13.0f, tx - 8 - hw2, ly + 16, C_SEC, hint);
        }

        if (ns->count == 0) {
            ov_draw_text_center(c, OV_FONT_BOLD, 19.0f, lx + lw / 2, ly + 190, C_PRI,
                                "No game dumps found in NAND user:/project_spider/ or on the SD card");
            ov_draw_text_center(c, OV_FONT_REGULAR, 15.0f, lx + lw / 2, ly + 228, C_SEC,
                                "Copy .nup / .nsp / .nsz / .xci / .xcz into 1: Project Spider (NAND), or onto the SD card");
            ov_draw_text_center(c, OV_FONT_REGULAR, 15.0f, lx + lw / 2, ly + 252, C_SEC,
                                "(sdmc:/ root, games/, dumps/, nup/, nsp/, xci/, switch/ouncevault/ — up to 3 folders deep),");
            ov_draw_text_center(c, OV_FONT_REGULAR, 15.0f, lx + lw / 2, ly + 276, C_SEC,
                                "then come back here and press Y to rescan and A to run preflight & install.");
            return;
        }

        ov_touch_add(OV_HIT_SCROLL, lx, ly, lw, lh, 70, OV_LIST_NUP_DUMPS, 0);
        int rows = (lh - 54) / nup_step;
        if (rows > 6) rows = 6;
        if (rows < 4) rows = 4;
        for (int r = 0; r < rows; r++) {
            int i = v->nup_scroll + r;
            if (i >= ns->count) break;
            const OvNupItem *it = &ns->items[i];
            int ry = ly + 48 + r * nup_step;
            bool sel = (i == v->nup_sel);
            ov_touch_add(OV_HIT_ROW, lx + 12, ry, lw - 24, 62, i, OV_LIST_NUP_DUMPS, 0);

            if (sel) {
                ov_fill_rrect(c, lx + 12, ry, lw - 24, 62, 11.0f, ov_rgb(0x2C, 0x40, 0x2E));
                ov_stroke_rrect(c, lx + 12, ry, lw - 24, 62, 11.0f, 1.4f, ov_rgba(0xC8, 0xB5, 0x7A, 200));
                ov_fill_rrect(c, lx + 16, ry + 10, 4, 42, 2.0f, C_CYAN);
            } else {
                ov_fill_rrect(c, lx + 12, ry, lw - 24, 62, 11.0f, ov_rgba(255, 255, 255, 6));
            }

            const char *fmt = it->fmt_label[0] ? it->fmt_label : ov_nup_format_label(it->format);
            uint32_t bc = C_CYAN;
            if (!it->valid) bc = C_ROSE;
            else if (it->keys_missing) bc = C_AMBER;
            else if (it->format == OV_DUMP_NSP || it->format == OV_DUMP_NSZ) bc = C_EMERALD;
            else if (it->format == OV_DUMP_XCI || it->format == OV_DUMP_XCZ) bc = C_PURPLE;
            else if (it->addons > 0 || it->empty_base) bc = C_AMBER;

            // Left cached 48x48 game icon (pure RAM lookup) with format badge fallback
            int iw = 0, ih = 0;
            const uint32_t *icon = ov_icons_lookup_dump(it->path, &iw, &ih);
            int text_x = lx + 96;
            if (icon) {
                ov_blit_rgba_rrect(c, lx + 28, ry + 7, 48, 48, 9.0f, icon, iw, ih);
                ov_stroke_rrect(c, lx + 28, ry + 7, 48, 48, 9.0f, 1.1f, (bc & 0x00FFFFFF) | 0x99000000);
                text_x = lx + 88;
            } else {
                ov_fill_rrect(c, lx + 28, ry + 12, 54, 38, 9.0f, (bc & 0x00FFFFFF) | 0x22000000);
                ov_stroke_rrect(c, lx + 28, ry + 12, 54, 38, 9.0f, 1.1f, (bc & 0x00FFFFFF) | 0x99000000);
                ov_draw_text_center(c, OV_FONT_BOLD, 13.5f, lx + 55, ry + 23, bc, fmt);
            }

            // Source badge + display path: [SD] sdmc:/... or [NAND] user:/project_spider/...
            char src_path[600];
            if (it->on_sd) {
                snprintf(src_path, sizeof(src_path), "[SD] sdmc:/%s", it->rel_path);
            } else {
                snprintf(src_path, sizeof(src_path), "[NAND] user:/project_spider/%s", it->rel_path);
            }

            // Title + TitleID + Version
            ov_draw_text_ellipsis(c, OV_FONT_BOLD, 17.0f, text_x, ry + 9, lw - 380, C_PRI, it->name);
            char meta[256];
            uint32_t meta_col = C_SEC;
            if (!it->valid) {
                meta_col = C_ROSE;
                snprintf(meta, sizeof(meta), "%s%s%s",
                         src_path, it->note[0] ? "  •  " : "", it->note);
            } else if (it->keys_missing) {
                meta_col = C_AMBER;
                snprintf(meta, sizeof(meta), "%s  •  %s",
                         it->note[0] ? it->note : ("Requires " OV_DEFAULT_KEYS_DISPLAY),
                         src_path);
            } else if (it->title_id) {
                snprintf(meta, sizeof(meta), "%016llX  •  %s  •  %s",
                         (unsigned long long)it->title_id,
                         it->version[0] ? it->version : "v0",
                         src_path);
            } else {
                snprintf(meta, sizeof(meta), "%s%s%s",
                         src_path, it->note[0] ? "  •  " : "", it->note);
            }
            ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.0f, text_x, ry + 36, lw - 340, meta_col, meta);

            // Status pills (middle-right, spaced dynamically by rendered width)
            int px = lx + lw - 210;
            if (it->queued) {
                px -= pill(c, px, ry + 16, "QUEUED", C_EMERALD) + 8;
            }
            if (it->kind == OV_DUMP_KIND_DLC) {
                px -= pill(c, px, ry + 16, "DLC", C_AMBER) + 8;
            } else if (it->kind == OV_DUMP_KIND_UPDATE) {
                px -= pill(c, px, ry + 16, "UPD", C_CYAN) + 8;
            }
            if (icon) {
                px -= pill(c, px, ry + 16, fmt, bc) + 8;
            }
            if (it->already_on_home) {
                px -= pill(c, px, ry + 16, "ON HOME", C_EMERALD) + 8;
            }
            if (it->keys_missing) {
                px -= pill(c, px, ry + 16, "NO KEYS", C_ROSE) + 8;
            }
            if (it->empty_base) {
                px -= pill(c, px, ry + 16, "EMPTY BASE", C_AMBER) + 8;
            }
            if (it->is_split) {
                px -= pill(c, px, ry + 16, "SPLIT", C_PURPLE) + 8;
            } else if (it->size >= 0xFFFF0000ULL) {
                px -= pill(c, px, ry + 16, ">4 GB", C_CYAN) + 8;
            }
            if (it->addons > 0) {
                char dlc_lbl[24];
                snprintf(dlc_lbl, sizeof(dlc_lbl), "DLC +%d", it->addons);
                px -= pill(c, px, ry + 16, dlc_lbl, C_AMBER) + 8;
            }

            // Right size column
            char sz[32], nd[48];
            ov_format_bytes(it->size, sz, sizeof(sz));
            ov_draw_text_right(c, OV_FONT_BOLD, 16.0f, lx + lw - 24, ry + 11, C_PRI, sz);
            if (it->valid && it->est_nand_bytes) {
                char e[32];
                ov_format_bytes(it->est_nand_bytes, e, sizeof(e));
                snprintf(nd, sizeof(nd), "HOME: ~%s", e);
                ov_draw_text_right(c, OV_FONT_REGULAR, 12.5f, lx + lw - 24, ry + 36, C_MUTED, nd);
            }
        }
    } else if (ns->view_mode == OV_NUP_VIEW_HOME) {
        // ---- HOME Titles list (Remove / Repair) ----
        ov_draw_text(c, OV_FONT_BOLD, 16.0f, lx + 20, ly + 15, C_PRI, "Installed HOME Titles  •  System Memory & SD");
        ov_draw_text_right(c, OV_FONT_REGULAR, 13.5f, lx + lw - 20, ly + 17, C_SEC,
                           "A: Repair  •  B: Cover  •  ZR: Saves  •  Y: Remove  •  ZL: Blacklist");

        if (ns->home_count == 0) {
            ov_draw_text_center(c, OV_FONT_BOLD, 18.0f, lx + lw / 2, ly + 200, C_PRI,
                                "No titles installed via OunceVault / SeedSwap yet");
            ov_draw_text_center(c, OV_FONT_REGULAR, 15.0f, lx + lw / 2, ly + 236, C_SEC,
                                "Press X to switch back to NAND game dumps and install a game.");
            return;
        }

        ov_touch_add(OV_HIT_SCROLL, lx, ly, lw, lh, 70, OV_LIST_HOME, 0);
        int rows = (lh - 54) / nup_step;
        if (rows > 6) rows = 6;
        if (rows < 4) rows = 4;
        for (int r = 0; r < rows; r++) {
            int i = v->home_scroll + r;
            if (i >= ns->home_count) break;
            const OvHomeTitle *ht = &ns->home[i];
            int ry = ly + 48 + r * nup_step;
            bool sel = (i == v->home_sel);
            ov_touch_add(OV_HIT_ROW, lx + 12, ry, lw - 24, 62, i, OV_LIST_HOME, 0);

            if (sel) {
                ov_fill_rrect(c, lx + 12, ry, lw - 24, 62, 11.0f, ov_rgb(0x2A, 0x3E, 0x2C));
                ov_stroke_rrect(c, lx + 12, ry, lw - 24, 62, 11.0f, 1.4f, ov_rgba(0x85, 0xA8, 0x76, 190));
                ov_fill_rrect(c, lx + 16, ry + 10, 4, 42, 2.0f, C_EMERALD);
            } else {
                ov_fill_rrect(c, lx + 12, ry, lw - 24, 62, 11.0f, ov_rgba(255, 255, 255, 6));
            }

            uint32_t bc = ht->complete ? C_EMERALD : C_AMBER;
            int iw = 0, ih = 0;
            const uint32_t *icon = ov_icons_lookup_home(ht->app_id, &iw, &ih);
            int text_x = lx + 106;
            if (icon) {
                ov_blit_rgba_rrect(c, lx + 28, ry + 7, 48, 48, 9.0f, icon, iw, ih);
                ov_stroke_rrect(c, lx + 28, ry + 7, 48, 48, 9.0f, 1.1f, (bc & 0x00FFFFFF) | 0x99000000);
                text_x = lx + 88;
            } else {
                ov_fill_rrect(c, lx + 28, ry + 12, 64, 38, 9.0f, (bc & 0x00FFFFFF) | 0x22000000);
                ov_stroke_rrect(c, lx + 28, ry + 12, 64, 38, 9.0f, 1.1f, (bc & 0x00FFFFFF) | 0x99000000);
                ov_draw_text_center(c, OV_FONT_BOLD, 13.0f, lx + 60, ry + 23, bc, ht->on_nand ? "NAND" : "SD");
            }

            ov_draw_text_ellipsis(c, OV_FONT_BOLD, 17.0f, text_x, ry + 9, lw - 340, C_PRI, ht->name);
            char meta[220];
            if (ht->dlc > 0 && ht->complete) {
                snprintf(meta, sizeof(meta), "%016llX  •  %s  •  %d DLC  •  HOME record OK",
                         (unsigned long long)ht->app_id,
                         ht->display_version[0] ? ht->display_version : "v0",
                         ht->dlc);
            } else {
                snprintf(meta, sizeof(meta), "%016llX  •  %s  •  %s",
                         (unsigned long long)ht->app_id,
                         ht->display_version[0] ? ht->display_version : "v0",
                         ht->complete ? "HOME record OK" : "INCOMPLETE — open Incomplete Ops (ZR) to clean up");
            }
            ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.5f, text_x, ry + 36, lw - 320, ht->complete ? C_SEC : C_AMBER, meta);

            int px = lx + lw - 165;
            if (icon) {
                px -= pill(c, px, ry + 16, ht->on_nand ? "NAND" : "SD", bc) + 8;
            }
            if (!ht->complete) {
                px -= pill(c, px, ry + 16, "INCOMPLETE", C_AMBER) + 8;
            }
            if (ht->dlc > 0) {
                char dl[24];
                snprintf(dl, sizeof(dl), "DLC +%d", ht->dlc);
                px -= pill(c, px, ry + 16, dl, C_CYAN) + 8;
            }

            char sz[32];
            ov_format_bytes(ht->bytes, sz, sizeof(sz));
            ov_draw_text_right(c, OV_FONT_BOLD, 16.0f, lx + lw - 24, ry + 19, C_PRI, sz);
        }
    } else {
        // ---- Dedicated Incomplete Operations & Recovery Screen ----
        ov_draw_text(c, OV_FONT_BOLD, 16.0f, lx + 20, ly + 15, C_AMBER, "Incomplete Operations & Recovery");
        ov_draw_text_right(c, OV_FONT_REGULAR, 13.0f, lx + lw - 20, ly + 17, C_SEC,
                           "Engine does not support partial resume — clean up interrupted entries before retrying");

        int list_y = ly + 50;
        int rows = 6;
        if (ns->journal_pending) {
            ov_fill_rrect(c, lx + 16, ly + 46, lw - 32, 46, 10.0f, (C_ROSE & 0x00FFFFFF) | 0x24000000);
            ov_stroke_rrect(c, lx + 16, ly + 46, lw - 32, 46, 10.0f, 1.3f, (C_ROSE & 0x00FFFFFF) | 0xCC000000);
            ov_draw_text_ellipsis(c, OV_FONT_BOLD, 14.5f, lx + 30, ly + 59, lw - 320, C_PRI, ns->journal_summary);
            ov_draw_text_right(c, OV_FONT_BOLD, 13.5f, lx + lw - 30, ly + 60, C_AMBER, "Press ZL to clear journal");
            list_y = ly + 104;
            rows = 5;
        }

        if (ns->incomplete_count == 0) {
            ov_draw_text_center(c, OV_FONT_BOLD, 18.0f, lx + lw / 2, list_y + 140,
                                ns->journal_pending ? C_AMBER : C_EMERALD,
                                ns->journal_pending ? "No incomplete HOME installs (pending journal above)"
                                                    : "No incomplete or orphaned installations found");
            ov_draw_text_center(c, OV_FONT_REGULAR, 14.5f, lx + lw / 2, list_y + 174, C_SEC,
                                "Interrupted installs appear here automatically so you can clean them up and reclaim space.");
            return;
        }

        // Gather indices of incomplete entries
        int inc_idx[OV_MAX_HOME];
        int inc_n = 0;
        for (int i = 0; i < ns->home_count && inc_n < OV_MAX_HOME; i++) {
            if (!ns->home[i].complete) inc_idx[inc_n++] = i;
        }

        int max_inc_rows = (ly + lh - list_y - 6) / nup_step;
        if (max_inc_rows < 3) max_inc_rows = 3;
        if (rows > max_inc_rows) rows = max_inc_rows;
        ov_touch_add(OV_HIT_SCROLL, lx, ly, lw, lh, 70, OV_LIST_INCOMPLETE, 0);
        for (int r = 0; r < rows; r++) {
            int k = v->inc_scroll + r;
            if (k >= inc_n) break;
            const OvHomeTitle *ht = &ns->home[inc_idx[k]];
            int ry = list_y + r * nup_step;
            ov_touch_add(OV_HIT_ROW, lx + 12, ry, lw - 24, 62, k, OV_LIST_INCOMPLETE, 0);
            bool sel = (k == v->inc_sel);

            if (sel) {
                ov_fill_rrect(c, lx + 12, ry, lw - 24, 62, 11.0f, ov_rgb(0x3A, 0x32, 0x22));
                ov_stroke_rrect(c, lx + 12, ry, lw - 24, 62, 11.0f, 1.4f, ov_rgba(0xD9, 0xB4, 0x5A, 190));
                ov_fill_rrect(c, lx + 16, ry + 10, 4, 42, 2.0f, C_AMBER);
            } else {
                ov_fill_rrect(c, lx + 12, ry, lw - 24, 62, 11.0f, ov_rgba(255, 255, 255, 6));
            }

            ov_fill_rrect(c, lx + 28, ry + 12, 64, 38, 9.0f, (C_AMBER & 0x00FFFFFF) | 0x22000000);
            ov_stroke_rrect(c, lx + 28, ry + 12, 64, 38, 9.0f, 1.1f, (C_AMBER & 0x00FFFFFF) | 0xAA000000);
            ov_draw_text_center(c, OV_FONT_BOLD, 12.5f, lx + 60, ry + 23, C_AMBER, ht->on_nand ? "NAND" : "SD");

            ov_draw_text_ellipsis(c, OV_FONT_BOLD, 17.0f, lx + 106, ry + 9, 640, C_PRI, ht->name);
            char sz[32], meta[200];
            ov_format_bytes(ht->bytes, sz, sizeof(sz));
            snprintf(meta, sizeof(meta), "%016llX  •  Written: %d content(s), %s  •  Storage: %s",
                     (unsigned long long)ht->app_id, ht->contents, sz,
                     ht->on_nand ? "System Memory (NAND)" : "SD Card");
            ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.5f, lx + 106, ry + 36, 760, C_SEC, meta);

            pill(c, lx + lw - 24, ry + 16, "A / Y: CLEAN UP", C_ROSE);
        }
    }
}


// ---------------- tab 4: Switch 2 .nro -> HOME Forwarders ----------------
static void draw_forwarders(OvCanvas *c, const V2State *v) {
    const OvFwdState *fs = &v->fwd;
    const OvNupState *ns = &v->nup;
    OvLayoutRect cr = get_content_rect();
    int top_h = 58;
    card(c, cr.x, cr.y, cr.w, top_h);
    ov_draw_text(c, OV_FONT_BOLD, 17.0f, cr.x + 20, cr.y + 8, C_PRI, "Switch 2 HOME Forwarders (.nro -> HOME)");

    const OvDonor *dn = (fs->donor_count > 0 && fs->donor_sel >= 0 && fs->donor_sel < fs->donor_count)
                            ? &fs->donors[fs->donor_sel] : NULL;
    char sub[220];
    if (dn && dn->sw2) {
        snprintf(sub, sizeof(sub), "Donor: %.48s (%016llX)%s  •  Built: %d",
                 dn->label, (unsigned long long)dn->host_pid,
                 dn->has_codeinfo ? " [HOME Ready]" : " [.nsp only]", fs->built_count);
    } else {
        snprintf(sub, sizeof(sub), "No Switch 2 (04...) donor found yet — press Y to auto-harvest from console");
    }
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.5f, cr.x + 20, cr.y + 34, cr.w - 420,
                          (dn && dn->sw2 && dn->has_codeinfo) ? C_SEC : C_AMBER, sub);

    int px = cr.x + cr.w - 18;
    if (ns->keys_present) px -= pill(c, px, cr.y + 14, "prod.keys OK", C_EMERALD) + 10;
    else px -= pill(c, px, cr.y + 14, "NO prod.keys (.nsp only)", C_AMBER) + 10;
    if (dn && dn->sw2 && dn->has_codeinfo) px -= pill(c, px, cr.y + 14, "SW2 DONOR READY", C_CYAN) + 10;
    else if (dn && dn->sw2) px -= pill(c, px, cr.y + 14, "DONOR (NO CODEINFO)", C_AMBER) + 10;
    else px -= pill(c, px, cr.y + 14, "NO SW2 DONOR", C_ROSE) + 10;

    int lx = cr.x, ly = cr.y + top_h + 12, lw = cr.w, lh = cr.h - top_h - 12;
    int fwd_step = (lh >= 478) ? 62 : ((lh >= 448) ? 58 : 54);
    card(c, lx, ly, lw, lh);
    ov_touch_add(OV_HIT_SCROLL, lx, ly, lw, lh, 62, OV_LIST_FWD, 0);
    char hdr[128];
    snprintf(hdr, sizeof(hdr), "SD Homebrew Apps (%d found in sdmc:/hbmenu.nro & sdmc:/switch/)", fs->count);
    ov_draw_text(c, OV_FONT_BOLD, 14.5f, lx + 20, ly + 14, C_PRI, hdr);
    if (v->fwd_last[0]) {
        ov_draw_text_right(c, OV_FONT_REGULAR, 12.5f, lx + lw - 20, ly + 16,
                           v->fwd_last_ok ? C_EMERALD : C_ROSE, v->fwd_last);
    } else {
        ov_draw_text_right(c, OV_FONT_REGULAR, 12.5f, lx + lw - 20, ly + 16, C_MUTED,
                           "Tip: You can also press A on any SD .nro in the Files tab");
    }

    if (fs->count == 0) {
        ov_draw_text_center(c, OV_FONT_BOLD, 18.0f, lx + lw / 2, ly + 200, C_AMBER,
                            "No .nro files found on SD card");
        ov_draw_text_center(c, OV_FONT_REGULAR, 14.5f, lx + lw / 2, ly + 232, C_SEC,
                            "Place homebrew .nro files in sdmc:/switch/ or sdmc:/hbmenu.nro and press Y to rescan.");
        return;
    }

    int rows = (lh - 48) / fwd_step;
    if (rows > 7) rows = 7;
    if (rows < 5) rows = 5;
    for (int r = 0; r < rows; r++) {
        int idx = v->fwd_scroll + r;
        if (idx < 0 || idx >= fs->count) break;
        const OvFwdApp *a = &fs->apps[idx];
        int ry = ly + 44 + r * fwd_step;
        bool sel = (idx == v->fwd_sel);
        ov_touch_add(OV_HIT_ROW, lx + 12, ry, lw - 24, 54, idx, OV_LIST_FWD, 0);

        if (sel) {
            ov_fill_rrect(c, lx + 12, ry, lw - 24, 54, 10.0f, ov_rgb(0x23, 0x3A, 0x2B));
            ov_stroke_rrect(c, lx + 12, ry, lw - 24, 54, 10.0f, 1.4f, ov_rgba(0x7A, 0xC2, 0x83, 190));
            ov_fill_rrect(c, lx + 16, ry + 9, 4, 36, 2.0f, C_EMERALD);
        } else {
            ov_fill_rrect(c, lx + 12, ry, lw - 24, 54, 10.0f, ov_rgba(255, 255, 255, 6));
        }

        uint32_t bc = a->has_spaces ? C_ROSE : (a->has_icon ? C_CYAN : C_AMBER);
        const char *bl = a->has_spaces ? "SPACE" : (a->has_icon ? "ICON" : "AUTO");
        ov_fill_rrect(c, lx + 26, ry + 10, 62, 34, 8.0f, (bc & 0x00FFFFFF) | 0x22000000);
        ov_stroke_rrect(c, lx + 26, ry + 10, 62, 34, 8.0f, 1.0f, (bc & 0x00FFFFFF) | 0xAA000000);
        ov_draw_text_center(c, OV_FONT_BOLD, 11.5f, lx + 57, ry + 20, bc, bl);

        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 16.0f, lx + 102, ry + 7, lw - 340, C_PRI, a->title);
        char sz[32], meta[260];
        ov_format_bytes(a->size, sz, sizeof(sz));
        snprintf(meta, sizeof(meta), "sdmc:%s  •  %s%s%s  •  %s",
                 a->sd_path,
                 a->author[0] ? a->author : "Homebrew",
                 a->version[0] ? " v" : "", a->version, sz);
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.5f, lx + 102, ry + 31, lw - 340,
                              a->has_spaces ? C_ROSE : C_SEC, meta);

        if (a->has_spaces) {
            pill(c, lx + lw - 24, ry + 13, "RENAME (NO SPACES)", C_ROSE);
        } else if (sel) {
            pill(c, lx + lw - 24, ry + 13, "A: INSTALL TO HOME", C_EMERALD);
        }
    }
}


// ---------------- tab 5: Log Viewer ----------------
static void draw_log(OvCanvas *c, const V2State *v) {
    const OvNupState *ns = &v->nup;
    OvLayoutRect cr = get_content_rect();
    int top_h = 56;
    card(c, cr.x, cr.y, cr.w, top_h);
    ov_draw_text(c, OV_FONT_BOLD, 17.0f, cr.x + 20, cr.y + 8, C_PRI, "Engine & Installer Log");
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.5f, cr.x + 20, cr.y + 33, cr.w - 300, C_MUTED,
                 "Export destination: " OV_LOGS_DISPLAY_DIR "/ouncevault_YYYYMMDD_HHMMSS.log");

    int px = cr.x + cr.w - 18;
    if (ns->incomplete_count > 0 || ns->journal_pending) {
        char warn[48];
        snprintf(warn, sizeof(warn), "RECOVERY NEEDED (%d)", ns->incomplete_count + (ns->journal_pending ? 1 : 0));
        px -= pill(c, px, cr.y + 13, warn, C_AMBER) + 10;
    }
    pill(c, px, cr.y + 13, "LIVE BUFFER", C_CYAN);

    int lx = cr.x, ly = cr.y + top_h + 12, lw = cr.w, lh = cr.h - top_h - 12;
    card(c, lx, ly, lw, lh);
    ov_touch_add(OV_HIT_SCROLL, lx, ly, lw, lh, 22, OV_LIST_LOG, 0);

    const char *raw = ov_nup_get_log();
    const char *lines[512];
    int lens[512];
    int nlines = 0;
    const char *p = raw;
    while (p && *p && nlines < 512) {
        const char *nl = strchr(p, '\n');
        int len = nl ? (int)(nl - p) : (int)strlen(p);
        if (len > 0 && p[len - 1] == '\r') len--;
        lines[nlines] = p;
        lens[nlines] = len;
        nlines++;
        if (!nl) break;
        p = nl + 1;
    }

    int vis = (lh - 68) / 22;
    if (vis < 8) vis = 8;
    if (vis > 19) vis = 19;
    int max_scroll = nlines > vis ? nlines - vis : 0;
    int scroll = v->log_scroll;
    if (scroll < 0) scroll = 0;
    if (scroll > max_scroll) scroll = max_scroll;

    char hdr[80];
    if (nlines == 0) snprintf(hdr, sizeof(hdr), "0 lines");
    else snprintf(hdr, sizeof(hdr), "Lines %d-%d of %d   •   Up/Down: scroll",
                  scroll + 1, (scroll + vis < nlines ? scroll + vis : nlines), nlines);
    ov_draw_text(c, OV_FONT_BOLD, 14.0f, lx + 20, ly + 14, C_PRI, "app_log() Output");
    ov_draw_text_right(c, OV_FONT_REGULAR, 13.0f, lx + lw - 20, ly + 15, C_MUTED, hdr);

    ov_fill_rrect(c, lx + 14, ly + 42, lw - 28, lh - 56, 10.0f, ov_rgb(0x14, 0x1E, 0x16));
    ov_stroke_rrect(c, lx + 14, ly + 42, lw - 28, lh - 56, 10.0f, 1.0f, C_BORDER);

    for (int r = 0; r < vis; r++) {
        int idx = scroll + r;
        if (idx >= nlines) break;
        char buf[220];
        int copy_n = lens[idx] < (int)sizeof(buf) - 1 ? lens[idx] : (int)sizeof(buf) - 1;
        memcpy(buf, lines[idx], (size_t)copy_n);
        buf[copy_n] = 0;

        uint32_t col = C_SEC;
        if (strstr(buf, "ERROR") || strstr(buf, "failed") || strstr(buf, "blocked")) col = C_ROSE;
        else if (strstr(buf, "WARN") || strstr(buf, "incomplete") || strstr(buf, "journal") || strstr(buf, "skipped")) col = C_AMBER;
        else if (strstr(buf, "Installed") || strstr(buf, "Exported") || strstr(buf, "Cleaned")) col = C_EMERALD;

        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.0f, lx + 26, ly + 52 + r * 22, lw - 52, col, buf);
    }
}

static void draw_files(OvCanvas *c, const V2State *v) {
    const AppState *st = &v->fs;
    OvLayoutRect cr = get_content_rect();
    int top_h = 60;
    int hw = (cr.w - 16) / 2;
    card(c, cr.x, cr.y, hw, top_h);
    space_line_w(c, cr.x + 18, cr.y + 8, hw - 36, "NAND USER", &st->user_info, false);
    if (st->active_tab == TAB_USER_ROOT) {
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 12.0f, cr.x + 18, cr.y + 34, hw - 36, C_AMBER, "WARNING: Root USER NAND (user:/) — Contents/ and save/ live here");
    } else {
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.0f, cr.x + 18, cr.y + 34, hw - 36, C_MUTED, "Safe zone: user:/project_spider/   •   everything else read-only");
    }
    int rx = cr.x + hw + 16;
    card(c, rx, cr.y, cr.w - hw - 16, top_h);
    space_line_w(c, rx + 18, cr.y + 8, hw - 36, "microSD", &st->sd_info, true);
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.0f, rx + 18, cr.y + 34, hw - 36, C_MUTED, "X on SD: copy selected item to user:/project_spider/");

    int lx = cr.x, ly = cr.y + top_h + 12, lw = cr.w, lh = cr.h - top_h - 12;
    int file_step = (lh >= 472) ? 52 : ((lh >= 444) ? 49 : 46);
    card(c, lx, ly, lw, lh);
    ov_touch_add(OV_HIT_SCROLL, lx, ly + 46, lw, lh - 46, 52, OV_LIST_FILES, 0);
    bool spider = st->active_tab == TAB_USER;
    bool sd = st->active_tab == TAB_SD;
    bool root = st->active_tab == TAB_USER_ROOT;
    // storage switcher: Project Spider / SD Card / Root USER NAND
    ov_fill_rrect(c, lx + 12, ly + 10, 188, 30, 8.0f, spider ? ov_rgba(0x6E, 0x8F, 0x63, 55) : ov_rgb(0x26, 0x37, 0x28));
    ov_draw_text_center(c, OV_FONT_BOLD, 13.0f, lx + 106, ly + 16, spider ? C_CYAN : C_MUTED, "ZL  Project Spider");
    ov_touch_add(OV_HIT_SUBTAB, lx + 12, ly + 10, 188, 30, 0, OV_SUB_FILES, 0);
    ov_fill_rrect(c, lx + 208, ly + 10, 150, 30, 8.0f, sd ? ov_rgba(0xC8, 0xB5, 0x7A, 48) : ov_rgb(0x26, 0x37, 0x28));
    ov_draw_text_center(c, OV_FONT_BOLD, 13.0f, lx + 283, ly + 16, sd ? C_PURPLE : C_MUTED, "ZR  SD Card");
    ov_touch_add(OV_HIT_SUBTAB, lx + 208, ly + 10, 150, 30, 1, OV_SUB_FILES, 0);
    ov_fill_rrect(c, lx + 366, ly + 10, 210, 30, 8.0f, root ? ov_rgba(0xD9, 0xB4, 0x5A, 70) : ov_rgb(0x26, 0x37, 0x28));
    ov_draw_text_center(c, OV_FONT_BOLD, 13.0f, lx + 471, ly + 16, root ? C_AMBER : C_MUTED, "L3  Root USER NAND");
    ov_touch_add(OV_HIT_SUBTAB, lx + 366, ly + 10, 210, 30, 2, OV_SUB_FILES, 0);
    if (v->files_move_active) {
        char mv[420];
        snprintf(mv, sizeof(mv), "Moving: %s  —  open target folder,  >  Move Here,  <  Cancel", v->files_move_name);
        int mv_w = lw - 690;
        if (mv_w < 200) mv_w = 200;
        ov_fill_rrect(c, lx + 584, ly + 8, mv_w, 32, 8.0f, ov_rgba(0xD9, 0xB4, 0x5A, 55));
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 13.5f, lx + 594, ly + 15, mv_w - 18, C_AMBER, mv);
    } else {
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 14.5f, lx + 588, ly + 16, lw - 680, root ? C_AMBER : C_PRI, st->cur_path[st->active_tab]);
    }
    char cnt[40];
    snprintf(cnt, sizeof(cnt), "%d items", st->entry_count);
    ov_draw_text_right(c, OV_FONT_REGULAR, 13.0f, lx + lw - 20, ly + 18, C_MUTED, cnt);

    int rows = (lh - 54) / file_step;
    if (rows > 8) rows = 8;
    if (rows < 5) rows = 5;
    int row_box_h = (file_step >= 50) ? 46 : (file_step - 5);
    if (st->entry_count == 0) {
        ov_draw_text_center(c, OV_FONT_REGULAR, 16.0f, lx + lw / 2, ly + 220, C_MUTED, "Empty folder (or storage not mounted)");
    }
    for (int r = 0; r < rows; r++) {
        int i = st->scroll_offset + r;
        if (i >= st->entry_count) break;
        const FileEntry *e = &st->entries[i];
        int ry = ly + 50 + r * file_step;
        ov_touch_add(OV_HIT_ROW, lx + 8, ry, lw - 16, row_box_h, i, OV_LIST_FILES, 0);
        if (i == st->selected) {
            ov_fill_rrect(c, lx + 8, ry, lw - 16, row_box_h, 9.0f, ov_rgb(0x2C, 0x40, 0x2E));
            ov_stroke_rrect(c, lx + 8, ry, lw - 16, row_box_h, 9.0f, 1.2f, ov_rgba(0x85, 0xA8, 0x76, 180));
        }
        if (e->is_dir) ov_icon_folder(c, lx + 22, ry + 10, 26, e->is_protected ? C_AMBER : C_CYAN);
        else ov_icon_file(c, lx + 24, ry + 9, 26, C_SEC, C_MUTED);
        ov_draw_text_ellipsis(c, e->is_dir ? OV_FONT_BOLD : OV_FONT_REGULAR, 16.0f, lx + 62, ry + 12, lw - 270, e->is_protected ? C_SEC : C_PRI, e->name);
        if (e->is_protected) {
            ov_icon_lock(c, lx + lw - 190, ry + 15, 16, C_AMBER);
            ov_draw_text_right(c, OV_FONT_REGULAR, 13.0f, lx + lw - 24, ry + 14, C_AMBER, "read-only");
        } else if (e->is_dir) {
            ov_draw_text_right(c, OV_FONT_REGULAR, 13.0f, lx + lw - 24, ry + 14, C_MUTED, "folder");
        } else {
            char sz[32];
            ov_format_bytes(e->size, sz, sizeof(sz));
            ov_draw_text_right(c, OV_FONT_REGULAR, 14.0f, lx + lw - 24, ry + 13, C_SEC, sz);
        }
    }
}

// ---------------- Themes & Appearance ----------------
static void draw_layout_wireframe(OvCanvas *c, int x, int y, int w, int h, int layout_idx, bool active) {
    uint32_t bg = ov_rgb(0x14, 0x1E, 0x16);
    uint32_t bar = active ? C_CYAN : C_SEC;
    uint32_t blk = active ? ov_rgba(0x85, 0xA8, 0x76, 130) : ov_rgb(0x26, 0x37, 0x28);
    ov_fill_rrect(c, x, y, w, h, 7.0f, bg);
    ov_stroke_rrect(c, x, y, w, h, 7.0f, 1.0f, active ? C_CYAN : C_BORDER);

    if (layout_idx == OV_LAYOUT_CLASSIC) {
        ov_fill_rrect(c, x + 5, y + 5, w - 10, 7, 2.0f, bar);
        ov_fill_rrect(c, x + 5, y + 15, w - 10, h - 28, 3.0f, blk);
        ov_fill_rrect(c, x + 5, y + h - 10, w - 10, 5, 2.0f, ov_rgb(0x26, 0x37, 0x28));
    } else if (layout_idx == OV_LAYOUT_CARDS) {
        ov_fill_rrect(c, x + 5, y + 5, 16, 6, 3.0f, bar);
        ov_fill_rrect(c, x + 24, y + 5, 16, 6, 3.0f, blk);
        ov_fill_rrect(c, x + 43, y + 5, w - 48, 6, 3.0f, blk);
        int lw = (w - 14) * 2 / 3;
        ov_fill_rrect(c, x + 5, y + 15, lw, h - 22, 3.0f, blk);
        ov_fill_rrect(c, x + 9 + lw, y + 15, w - 14 - lw, h - 22, 3.0f, bar);
    } else if (layout_idx == OV_LAYOUT_RAIL) {
        ov_fill_rrect(c, x + 5, y + 5, 14, h - 10, 3.0f, bar);
        ov_fill_rrect(c, x + 23, y + 5, w - 28, 7, 2.0f, blk);
        ov_fill_rrect(c, x + 23, y + 15, w - 28, h - 20, 3.0f, blk);
    } else {
        ov_fill_rrect(c, x + 5, y + 5, w - 10, 5, 2.0f, ov_rgb(0x26, 0x37, 0x28));
        ov_fill_rrect(c, x + 5, y + 13, w - 10, h - 27, 3.0f, blk);
        ov_fill_rrect(c, x + 12, y + h - 11, w - 24, 7, 3.5f, bar);
    }
}

static void draw_themes(OvCanvas *c, const V2State *v) {
    OvLayoutRect cr = get_content_rect();
    int top_h = 52;
    card(c, cr.x, cr.y, cr.w, top_h);
    ov_draw_text(c, OV_FONT_BOLD, 17.5f, cr.x + 20, cr.y + 6, C_PRI, "Themes, Layouts & Music");
    char sub[220];
    snprintf(sub, sizeof(sub), "Theme: %s  •  Layout: %s  •  Music: %s  •  Auto-saved to ui_settings.cfg",
             ov_theme_name(ov_theme_get()), ov_layout_name((int)ov_layout_get()),
             ov_audio_track_name(ov_audio_get_track()));
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.0f, cr.x + 20, cr.y + 30, cr.w - 300, C_SEC, sub);
    pill(c, cr.x + cr.w - 18, cr.y + 11, ov_audio_muted() ? "BGM: OFF [R3]" : "BGM: ON [R3]",
         ov_audio_muted() ? C_MUTED : C_EMERALD);
    {
        int aw = 148, ah = 30;
        int ax = cr.x + cr.w - 18 - 148 - aw - 10;
        int ay = cr.y + 11;
        ov_fill_rrect(c, ax, ay, aw, ah, 15.0f, ov_rgba(0x7A, 0xC2, 0x83, 48));
        ov_stroke_rrect(c, ax, ay, aw, ah, 15.0f, 1.4f, C_EMERALD);
        ov_draw_text_center(c, OV_FONT_BOLD, 12.5f, ax + aw / 2, ay + 7, C_EMERALD, "Arcade [L3]");
        ov_touch_add_key(ax, ay, aw, ah, OV_KEY_L3);
    }

    int music_h = 112;
    int gap = 12;
    int ly = cr.y + top_h + 8;
    int lh = cr.h - top_h - 8 - music_h - 8;
    if (lh < 220) lh = 220;
    int left_w = (cr.w - gap) * 63 / 100;
    int right_w = cr.w - gap - left_w;
    int right_x = cr.x + left_w + gap;

    // ---- Section 1: Color Themes (9 themes, 3x3 grid) ----
    card(c, cr.x, ly, left_w, lh);
    bool sec0 = (v->theme_focus_sec == 0);
    ov_draw_text(c, OV_FONT_BOLD, 15.0f, cr.x + 18, ly + 8, sec0 ? C_CYAN : C_PRI, "1. Color Themes (9)");
    ov_draw_text_right(c, OV_FONT_REGULAR, 12.0f, cr.x + left_w - 18, ly + 10, C_MUTED,
                       "Tap or D-Pad for instant live preview");

    int cols = 3, rows = 3;
    int pad = 14, cgap = 8, rgap = 8;
    int grid_y = ly + 34;
    int cell_w = (left_w - pad * 2 - cgap * (cols - 1)) / cols;
    int cell_h = (lh - 42 - rgap * (rows - 1)) / rows;
    int cur_th = ov_theme_get();
    bool compact = cell_h < 92;

    for (int i = 0; i < ov_theme_count(); i++) {
        int col_i = i % cols;
        int row_i = i / cols;
        int cx = cr.x + pad + col_i * (cell_w + cgap);
        int cy = grid_y + row_i * (cell_h + rgap);
        bool is_act = (i == cur_th);
        bool is_sel = (sec0 && v->theme_sel == i);

        ov_touch_add(OV_HIT_ROW, cx, cy, cell_w, cell_h, i, OV_LIST_THEMES, 0);

        ov_fill_rrect(c, cx, cy, cell_w, cell_h, 12.0f,
                      is_sel ? ov_rgb(0x2C, 0x40, 0x2E) : ov_rgb(0x17, 0x22, 0x19));
        ov_stroke_rrect(c, cx, cy, cell_w, cell_h, 12.0f,
                        (is_sel || is_act) ? 1.8f : 1.0f,
                        is_sel ? C_CYAN : (is_act ? C_PURPLE : C_BORDER));

        OvThemeSwatches sw;
        ov_theme_swatches(i, &sw);
        ov_theme_set_remap(false);
        int sx = cx + 10, sy = cy + (compact ? 6 : 10);
        int sw_w = cell_w - 20, sw_h = compact ? 22 : 34;
        if (sw_h > cell_h - 36) sw_h = cell_h - 36;
        if (sw_h < 12) sw_h = 12;
        ov_fill_rrect(c, sx, sy, sw_w, sw_h, 8.0f, sw.bg);
        ov_fill_rrect(c, sx + 4, sy + 3, sw_w * 45 / 100, sw_h - 6, 5.0f, sw.card);
        ov_fill_rrect(c, sx + sw_w - 58, sy + 4, 22, sw_h - 8, 5.0f, sw.accent);
        ov_fill_rrect(c, sx + sw_w - 32, sy + 4, 14, sw_h - 8, 5.0f, sw.highlight);
        ov_fill_rrect(c, sx + sw_w - 14, sy + 6, 8, sw_h - 12, 4.0f, sw.text);
        ov_stroke_rrect(c, sx, sy, sw_w, sw_h, 8.0f, 1.0f, (sw.accent & 0x00FFFFFF) | 0x88000000);
        ov_theme_set_remap(true);

        int name_y = cy + (compact ? 30 : 52);
        int tag_y = cy + (compact ? 48 : 74);
        if (tag_y + 16 > cy + cell_h) tag_y = cy + cell_h - 18;
        if (name_y + 16 > tag_y) name_y = tag_y - 18;
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, compact ? 13.0f : 14.5f, cx + 12, name_y, cell_w - 24, C_PRI, ov_theme_name(i));
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 11.5f, cx + 12, tag_y, cell_w - (is_act ? 78 : 24), C_MUTED, ov_theme_tag(i));
        if (is_act) {
            int aw = ov_text_width(OV_FONT_BOLD, 10.5f, "ACTIVE") + 14;
            ov_fill_rrect(c, cx + cell_w - 8 - aw, tag_y - 2, aw, 18, 9.0f, ov_rgba(0x7A, 0xC2, 0x83, 50));
            ov_stroke_rrect(c, cx + cell_w - 8 - aw, tag_y - 2, aw, 18, 9.0f, 1.0f, C_EMERALD);
            ov_draw_text_center(c, OV_FONT_BOLD, 10.5f, cx + cell_w - 8 - aw / 2, tag_y, C_EMERALD, "ACTIVE");
        }
    }

    // ---- Section 2: UI Layout (4 stacked cards) ----
    card(c, right_x, ly, right_w, lh);
    bool sec1 = (v->theme_focus_sec == 1);
    ov_draw_text(c, OV_FONT_BOLD, 15.0f, right_x + 16, ly + 8, sec1 ? C_CYAN : C_PRI, "2. UI Layout (4)");
    ov_draw_text_right(c, OV_FONT_REGULAR, 12.0f, right_x + right_w - 14, ly + 10, C_MUTED, "[X] Section");

    int lpad = 12, lgap = 8;
    int lcard_h = (lh - 40 - lgap * (OV_LAYOUT_COUNT - 1)) / OV_LAYOUT_COUNT;
    int cur_ly = (int)ov_layout_get();

    for (int i = 0; i < OV_LAYOUT_COUNT; i++) {
        int lx2 = right_x + lpad;
        int ly2 = ly + 32 + i * (lcard_h + lgap);
        int lw2 = right_w - lpad * 2;
        bool is_act = (i == cur_ly);
        bool is_sel = (sec1 && v->layout_sel == i);

        ov_touch_add(OV_HIT_ROW, lx2, ly2, lw2, lcard_h, i, OV_LIST_LAYOUTS, 0);

        ov_fill_rrect(c, lx2, ly2, lw2, lcard_h, 12.0f,
                      is_sel ? ov_rgb(0x2C, 0x40, 0x2E) : ov_rgb(0x17, 0x22, 0x19));
        ov_stroke_rrect(c, lx2, ly2, lw2, lcard_h, 12.0f,
                        (is_sel || is_act) ? 1.8f : 1.0f,
                        is_sel ? C_CYAN : (is_act ? C_PURPLE : C_BORDER));

        int wf_w = 64, wf_h = lcard_h - 14;
        if (wf_h > 48) wf_h = 48;
        if (wf_h < 18) wf_h = 18;
        draw_layout_wireframe(c, lx2 + 10, ly2 + (lcard_h - wf_h) / 2, wf_w, wf_h, i, is_act || is_sel);

        int tx = lx2 + 10 + wf_w + 10;
        int tw = lw2 - wf_w - 30;
        int name_y = ly2 + (lcard_h >= 70 ? 10 : 6);
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 14.0f, tx, name_y, tw - 58, C_PRI, ov_layout_name(i));
        if (is_act) {
            int aw = ov_text_width(OV_FONT_BOLD, 10.5f, "ACTIVE") + 14;
            ov_fill_rrect(c, lx2 + lw2 - 8 - aw, name_y, aw, 18, 9.0f, ov_rgba(0x7A, 0xC2, 0x83, 50));
            ov_stroke_rrect(c, lx2 + lw2 - 8 - aw, name_y, aw, 18, 9.0f, 1.0f, C_EMERALD);
            ov_draw_text_center(c, OV_FONT_BOLD, 10.5f, lx2 + lw2 - 8 - aw / 2, name_y + 2, C_EMERALD, "ACTIVE");
        }
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 11.5f, tx, name_y + 20, tw, C_SEC, ov_layout_desc(i));
        if (lcard_h >= 78) {
            const char *hint = (i == 0) ? "Original OunceVault layout"
                             : (i == 1) ? "Adds right-side Quick Inspector on Games"
                             : (i == 2) ? "Permanent vertical tab rail + telemetry"
                                        : "Large touch targets on floating bottom dock";
            ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 11.0f, tx, name_y + 38, tw, C_MUTED, hint);
        }
    }

    // ---- Section 3: Music (5 tracks) ----
    int my = ly + lh + 8;
    int mh = cr.y + cr.h - my;
    card(c, cr.x, my, cr.w, mh);
    bool sec2 = (v->theme_focus_sec == 2);
    ov_draw_text(c, OV_FONT_BOLD, 15.0f, cr.x + 16, my + 6, sec2 ? C_CYAN : C_PRI, "3. Music (5 tracks)");
    const char *mnote = ov_audio_custom_bgm_active()
        ? "Custom bgm.wav is playing  •  tap a track to use a built-in one"
        : "Left / Right live preview  •  R3 mute";
    ov_draw_text_right(c, OV_FONT_REGULAR, 12.0f, cr.x + cr.w - 16, my + 8, C_MUTED, mnote);

    int mpad = 12, mgap = 8;
    int mw = (cr.w - mpad * 2 - mgap * (OV_BGM_COUNT - 1)) / OV_BGM_COUNT;
    int mcard_y = my + 28;
    int mcard_h = mh - 36;
    if (mcard_h < 40) mcard_h = 40;
    int cur_bgm = ov_audio_get_track();
    bool wav_on = ov_audio_custom_bgm_active();

    for (int i = 0; i < OV_BGM_COUNT; i++) {
        int mx = cr.x + mpad + i * (mw + mgap);
        bool is_act = (!wav_on && i == cur_bgm);
        bool is_sel = (sec2 && v->bgm_sel == i);
        ov_touch_add(OV_HIT_ROW, mx, mcard_y, mw, mcard_h, i, OV_LIST_BGM, 0);
        ov_fill_rrect(c, mx, mcard_y, mw, mcard_h, 10.0f,
                      is_sel ? ov_rgb(0x2C, 0x40, 0x2E) : ov_rgb(0x17, 0x22, 0x19));
        ov_stroke_rrect(c, mx, mcard_y, mw, mcard_h, 10.0f,
                        (is_sel || is_act) ? 1.8f : 1.0f,
                        is_sel ? C_CYAN : (is_act ? C_PURPLE : C_BORDER));
        char num[8];
        snprintf(num, sizeof(num), "%d", i + 1);
        ov_draw_text(c, OV_FONT_BOLD, 12.0f, mx + 10, mcard_y + 6, C_MUTED, num);
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 13.5f, mx + 26, mcard_y + 5, mw - 36, C_PRI, ov_audio_track_name(i));
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 11.5f, mx + 10, mcard_y + 28, mw - 20, C_SEC, ov_audio_track_tag(i));
        if (is_act && mcard_h >= 62) {
            ov_draw_text(c, OV_FONT_BOLD, 10.5f, mx + 10, mcard_y + mcard_h - 20, C_EMERALD, "ACTIVE");
        }
    }
}

// ---------------- footer / modals ----------------
static void footer(OvCanvas *c, const V2State *v) {
    OvUiLayout ly = ov_layout_get();
    int y = 672;
    int x = 28;
    int max_x = 1252;

    if (ly == OV_LAYOUT_RAIL) {
        ov_fill_rrect(c, 216, 664, 1048, 44, 12.0f, ov_rgb(0x12, 0x1C, 0x15));
        ov_stroke_rrect(c, 216, 664, 1048, 44, 12.0f, 1.0f, C_BORDER);
        y = 674;
        x = 230;
        max_x = 1250;
    } else if (ly == OV_LAYOUT_DOCK) {
        ov_fill_rrect(c, 24, 602, 1232, 34, 10.0f, ov_rgb(0x12, 0x1C, 0x15));
        ov_stroke_rrect(c, 24, 602, 1232, 34, 10.0f, 1.0f, C_BORDER);
        y = 607;
        x = 38;
        max_x = 1244;
    } else {
        ov_fill_rect(c, 0, 656, OV_SCREEN_W, 64, ov_rgb(0x12, 0x1C, 0x15));
        if (ly == OV_LAYOUT_CARDS) {
            ov_fill_rect(c, 0, 656, OV_SCREEN_W, 1, C_BORDER);
        }
    }
    x = btn(c, x, y, "L/R", "Tabs");
    switch (v->tab) {
    case V2_TAB_USB:
        if (!v->usb_running) x = btn(c, x, y, "X", "Start MTP");
        else if (!(v->fs.mtp.transferring || v->fs.mtp.stream_finalizing)) x = btn(c, x, y, "X", "Stop MTP");
        if (v->usb_running && (v->fs.mtp.transferring || v->fs.mtp.stream_finalizing)) {
            x = btn(c, x, y, "Y", "Play Arcade");
        } else {
            x = btn(c, x, y, "Y", v->usb_root_user_on ? "Root NAND USB: ON" : "Root NAND USB: OFF");
            x = btn(c, x, y, "L3", "Arcade");
        }
        break;
    case V2_TAB_NUP:
        if (v->nup.view_mode == OV_NUP_VIEW_DUMPS) {
            x = btn(c, x, y, "A", "Install / Queue");
            x = btn(c, x, y, "ZR", "Queue [Q]");
            x = btn(c, x, y, "X", "View");
            x = btn(c, x, y, "Y", "Rescan");
            x = btn(c, x, y, "ZL", "Sig Plugin");
            x = btn(c, x, y, "L3", v->install_to_sd ? "Target: SD Card" : "Target: NAND");
        } else if (v->nup.view_mode == OV_NUP_VIEW_HOME) {
            x = btn(c, x, y, "A", "Repair");
            x = btn(c, x, y, "B", "Cover");
            x = btn(c, x, y, "ZR", "Saves");
            x = btn(c, x, y, "Y", "Remove");
            x = btn(c, x, y, "ZL", "Blacklist");
            x = btn(c, x, y, "X", "View");
            x = btn(c, x, y, "L3", "Extras");
        } else {
            x = btn(c, x, y, "A/Y", "Clean Up Selected");
            if (v->nup.journal_pending) x = btn(c, x, y, "ZL", "Clear Journal");
            x = btn(c, x, y, "X", "Switch View");
        }
        break;
    case V2_TAB_THEMES:
        x = btn(c, x, y, "A", "Apply");
        x = btn(c, x, y, "X", "Switch Section");
        x = btn(c, x, y, "-", "Next Theme");
        x = btn(c, x, y, "L3", "Arcade");
        break;
    case V2_TAB_LOG:
        x = btn(c, x, y, "X", "Save Log to SD");
        x = btn(c, x, y, "Y", "Incomplete Ops");
        break;
    case V2_TAB_LAUNCHER:
        x = btn(c, x, y, "A", "Launch");
        x = btn(c, x, y, "X", "Rescan");
        break;
    case V2_TAB_FORWARDERS:
        x = btn(c, x, y, "A", "Install to HOME");
        if (v->fwd.donor_count > 1) x = btn(c, x, y, "X", "Donor");
        x = btn(c, x, y, "Y", "Rescan & Harvest");
        break;
    case V2_TAB_KAIHEN:
        if (v->modinst.subview == 2) {
            x = btn(c, x, y, "A", "Install Mod");
            x = btn(c, x, y, "X", "Next View");
        } else if (v->modinst.subview == 1) {
            x = btn(c, x, y, "A", "Toggle ON/OFF");
            x = btn(c, x, y, "X", "Uninstall");
        } else {
            x = btn(c, x, y, "A", "Toggle ON/OFF");
            x = btn(c, x, y, "X", "Next View");
        }
        x = btn(c, x, y, "ZL/ZR", "View");
        x = btn(c, x, y, "Y", "Rescan");
        break;
    case V2_TAB_FILES:
        x = btn(c, x, y, "A", "Open / Info");
        x = btn(c, x, y, "B", "Up");
        x = btn(c, x, y, "ZL/ZR", "Storage / Root");
        x = btn(c, x, y, "L3", "Root NAND");
        if (v->files_move_active) {
            x = btn(c, x, y, ">", "Move Here");
            x = btn(c, x, y, "<", "Cancel Move");
        } else {
            x = btn(c, x, y, "X", "Copy to NAND");
            x = btn(c, x, y, "Y", "Delete");
            x = btn(c, x, y, ">", "Move");
        }
        break;
    default: break;
    }
    btn(c, x, y, "+", "Exit");

    if (ly == OV_LAYOUT_CLASSIC || ly == OV_LAYOUT_CARDS) {
        char th[96];
        snprintf(th, sizeof(th), "[-] %s  •  [R3] BGM: %s", ov_theme_name(ov_theme_get()), ov_audio_muted() ? "OFF" : "ON");
        int thw = ov_text_width(OV_FONT_REGULAR, 13.5f, th);
        if (max_x - thw > x + 8) {
            ov_draw_text_right(c, OV_FONT_REGULAR, 13.5f, max_x, y + 4, C_SEC, th);
            ov_touch_add_key(max_x - thw - 6, y - 8, thw + 12, 40, OV_KEY_MINUS);
        }
    } else if (ly == OV_LAYOUT_DOCK) {
        int dx = 40, dy = 644, dw = 1200, dh = 62;
        ov_fill_rrect(c, dx, dy, dw, dh, 20.0f, C_CARD);
        ov_stroke_rrect(c, dx, dy, dw, dh, 20.0f, 1.5f, ov_rgba(0x85, 0xA8, 0x76, 175));
        int dgap = 6, dpad = 10;
        int tw = (dw - dpad * 2 - dgap * (V2_TAB_COUNT - 1)) / V2_TAB_COUNT;
        for (int i = 0; i < V2_TAB_COUNT; i++) {
            int tx = dx + dpad + i * (tw + dgap);
            bool act = ((int)v->tab == i);
            if (act) {
                ov_fill_rrect(c, tx, dy + 8, tw, dh - 16, 13.0f, ov_rgba(0x6E, 0x8F, 0x63, 90));
                ov_stroke_rrect(c, tx, dy + 8, tw, dh - 16, 13.0f, 1.4f, ov_rgba(0xC8, 0xB5, 0x7A, 210));
                ov_fill_rrect(c, tx + tw / 2 - 18, dy + 11, 36, 3, 1.5f, C_CYAN);
            } else {
                ov_fill_rrect(c, tx, dy + 8, tw, dh - 16, 13.0f, ov_rgba(255, 255, 255, 6));
            }
            ov_draw_text_center(c, OV_FONT_BOLD, 13.0f, tx + tw / 2, dy + 23, act ? C_PRI : C_SEC, TAB_NAMES[i]);
            ov_touch_add(OV_HIT_TAB, tx, dy + 4, tw, dh - 8, i, 0, 0);
        }
    }
}

static void dim(OvCanvas *c) {
    ov_fill_rect(c, 0, 0, OV_SCREEN_W, OV_SCREEN_H, ov_rgba(0x0C, 0x14, 0x0E, 200));
}

// Touch: start a modal layer. Everything drawn before is background and ignored by hit-testing;
// the dimmed backdrop closes / cancels the modal (same as B) unless close_on_outside is false.
static void touch_modal_begin(bool close_on_outside) {
    ov_touch_set_modal_layer(true);
    if (close_on_outside)
        ov_touch_add(OV_HIT_OUTSIDE, 0, 0, OV_SCREEN_W, OV_SCREEN_H, 0, 0, 0);
    else
        ov_touch_add(OV_HIT_PANEL, 0, 0, OV_SCREEN_W, OV_SCREEN_H, 0, 0, 0);
}

static void touch_modal_panel(int x, int y, int w, int h) {
    ov_touch_add(OV_HIT_PANEL, x, y, w, h, 0, 0, 0);
}

static void modal_progress(OvCanvas *c, const V2State *v) {
    dim(c);
    bool can_cancel = v->prog_cancellable;
    touch_modal_begin(can_cancel);
    int w = 760, h = 230, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    touch_modal_panel(x, y, w, h);
    ov_draw_text(c, OV_FONT_BOLD, 20.0f, x + 28, y + 20, C_PRI, v->prog_title);
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 15.0f, x + 28, y + 58, w - 56, C_SEC, v->prog_file);
    double frac = v->prog_total ? (double)v->prog_done / (double)v->prog_total : v->prog_pct / 100.0;
    progress_bar(c, x + 28, y + 96, w - 56, 18, frac, ov_rgb(0x85, 0xA8, 0x76));
    char s[200], a[32], b[32];
    if (v->prog_total) {
        ov_format_bytes(v->prog_done, a, sizeof(a));
        ov_format_bytes(v->prog_total, b, sizeof(b));
        snprintf(s, sizeof(s), "%s / %s   •   %.0f%%   •   %.1f MB/s", a, b, frac * 100.0, v->prog_speed);
    } else {
        snprintf(s, sizeof(s), "%d%%", v->prog_pct);
    }
    ov_draw_text(c, OV_FONT_REGULAR, 15.0f, x + 28, y + 126, C_SEC, s);
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 154, w - 56, C_MUTED, v->prog_stage);
    {
        int aw = 210, ah = 34, ax = x + 28, ay = y + h - 46;
        ov_fill_rrect(c, ax, ay, aw, ah, 10.0f, ov_rgba(0x7A, 0xC2, 0x83, 55));
        ov_stroke_rrect(c, ax, ay, aw, ah, 10.0f, 1.5f, C_EMERALD);
        ov_draw_text_center(c, OV_FONT_BOLD, 13.5f, ax + aw / 2, ay + 8, C_PRI, "Play Arcade [Y]");
        ov_touch_add_key(ax, ay, aw, ah, OV_KEY_Y);
    }
    if (v->prog_cancellable || v->prog_total) ov_draw_text_right(c, OV_FONT_REGULAR, 13.0f, x + w - 28, y + 190, C_MUTED, "B: cancel");
    if (can_cancel) ov_touch_add_key(x + w - 150, y + 180, 130, 40, OV_KEY_B);
}


static void modal_user_root_warn(OvCanvas *c, const V2State *v, bool usb) {
    (void)v;
    touch_modal_begin(true);
    dim(c);
    int w = 860, h = 300, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    touch_modal_panel(x, y, w, h);
    ov_draw_text(c, OV_FONT_BOLD, 20.0f, x + 28, y + 20, C_AMBER,
                 usb ? "Unlock Root USER NAND over USB?" : "Open Root USER NAND (user:/)?");
    ov_draw_text(c, OV_FONT_REGULAR, 15.0f, x + 28, y + 64, C_PRI,
                 "This opens the full USER NAND root (user:/), not SYSTEM.");
    ov_draw_text(c, OV_FONT_REGULAR, 15.0f, x + 28, y + 94, C_SEC,
                 "user:/ contains Contents/ and save/.");
    ov_draw_text(c, OV_FONT_REGULAR, 15.0f, x + 28, y + 122, C_SEC,
                 "Changing or deleting system folders can break installed games or saves.");
    ov_draw_text(c, OV_FONT_REGULAR, 15.0f, x + 28, y + 150, C_SEC,
                 usb ? "When unlocked, Mac sees 5: Root USER NAND (user:/)."
                     : "Dumps in the root can be installed with A.");
    btn(c, x + 28, y + h - 52, "A", usb ? "Unlock Root USER NAND" : "Continue");
    btn(c, x + 360, y + h - 52, "B", "Cancel");
}

static void modal_confirm(OvCanvas *c, const V2State *v, bool launch) {
    touch_modal_begin(true);
    dim(c);
    int w = 760, h = 250, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    touch_modal_panel(x, y, w, h);
    if (launch) {
        ov_draw_text(c, OV_FONT_BOLD, 20.0f, x + 28, y + 20, C_PRI, "Launch from NAND?");
        if (v->apps.count > 0) {
            const OvApp *a = &v->apps.apps[v->app_sel];
            ov_draw_text_ellipsis(c, OV_FONT_BOLD, 18.0f, x + 28, y + 62, w - 56, C_CYAN, a->title);
            ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 92, w - 56, C_SEC, a->path);
        }
        ov_draw_text(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 124, C_SEC, "It will be copied to " OV_RUN_SLOT " (previous run slot is replaced),");
        ov_draw_text(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 146, C_SEC, "then OunceVault exits and kaiHEN starts it.");
    } else {
        ov_draw_text(c, OV_FONT_BOLD, 20.0f, x + 28, y + 20, C_ROSE, "Delete?");
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 17.0f, x + 28, y + 64, w - 56, C_PRI, v->fs.confirm_target_name);
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.5f, x + 28, y + 96, w - 56, C_SEC, v->fs.confirm_target_path);
        ov_draw_text(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 130, C_AMBER,
                     v->fs.confirm_target_is_dir ? "The folder and everything inside it will be deleted." : "This cannot be undone.");
    }
    btn(c, x + 28, y + h - 48, "A", launch ? "Launch" : "Delete");
    btn(c, x + 200, y + h - 48, "B", "Cancel");
}

static void modal_info(OvCanvas *c, const V2State *v) {
    touch_modal_begin(true);
    dim(c);
    int w = 860, h = 150 + v->info_count * 28, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    touch_modal_panel(x, y, w, h);
    ov_draw_text(c, OV_FONT_BOLD, 20.0f, x + 28, y + 20, v->info_bad ? C_ROSE : C_PRI, v->info_title);
    for (int i = 0; i < v->info_count; i++) {
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 15.0f, x + 28, y + 64 + i * 28, w - 56, C_SEC, v->info_lines[i]);
    }
    btn(c, x + 28, y + h - 44, "A / B", "Close");
}

static void modal_confirm_nup(OvCanvas *c, const V2State *v) {
    touch_modal_begin(true);
    dim(c);
    const OvPreflight *pf = &v->pending_pf;
    int w = 900, h = 456, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    touch_modal_panel(x, y, w, h);

    const char *fmt = ov_nup_format_label(v->pending_nup_fmt);
    bool is_nup = (v->pending_nup_fmt == OV_DUMP_NUP);
    uint32_t fmt_col = is_nup ? C_CYAN :
                       ((v->pending_nup_fmt == OV_DUMP_XCI || v->pending_nup_fmt == OV_DUMP_XCZ) ? C_PURPLE : C_EMERALD);

    char hdr[96];
    snprintf(hdr, sizeof(hdr), "Preflight Check  •  Install %s to HOME", fmt);
    ov_draw_text(c, OV_FONT_BOLD, 19.5f, x + 28, y + 18, pf->hard_blocked ? C_ROSE : fmt_col, hdr);

    // Top-right status pills
    int px = x + w - 28;
    px -= pill(c, px, y + 14, fmt, fmt_col) + 8;
    if (pf->empty_base) {
        px -= pill(c, px, y + 14, "EMPTY BASE", C_AMBER) + 8;
    }
    if (pf->dlc_count > 0) {
        char dlc_lbl[24];
        snprintf(dlc_lbl, sizeof(dlc_lbl), "DLC +%d", pf->dlc_count);
        px -= pill(c, px, y + 14, dlc_lbl, C_AMBER) + 8;
    }

    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 17.5f, x + 28, y + 54, w - 56, C_PRI, v->pending_nup_name);
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.0f, x + 28, y + 81, w - 56, C_MUTED, v->pending_nup_path);

    // Structured Preflight Panel
    int bx = x + 24, by = y + 108, bw = w - 48, bh = 176;
    ov_fill_rrect(c, bx, by, bw, bh, 11.0f, ov_rgb(0x17, 0x22, 0x19));
    ov_stroke_rrect(c, bx, by, bw, bh, 11.0f, 1.0f, C_BORDER);

    int rx = bx + 18, vx = bx + 168, ry = by + 14;
    const int row_h = 31;

    // 1. Content type
    ov_draw_text(c, OV_FONT_BOLD, 13.5f, rx, ry, C_MUTED, "Content:");
    char c_line[160];
    uint32_t c_col = C_PRI;
    if (pf->patch_without_base) {
        snprintf(c_line, sizeof(c_line), "%s  —  WARNING: Patch without base game", pf->content_type);
        c_col = C_AMBER;
    } else if (pf->empty_base) {
        snprintf(c_line, sizeof(c_line), "%s  —  Game-key card (content in update branch)", pf->content_type);
        c_col = C_AMBER;
    } else {
        snprintf(c_line, sizeof(c_line), "%s", pf->content_type[0] ? pf->content_type : "Base Game");
    }
    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 13.5f, vx, ry, bw - 186, c_col, c_line);
    ry += row_h;

    // 2. Firmware check
    ov_draw_text(c, OV_FONT_BOLD, 13.5f, rx, ry, C_MUTED, "Firmware:");
    char fw_line[160];
    uint32_t fw_col = C_EMERALD;
    if (pf->has_req_fw) {
        if (pf->fw_too_high) {
            snprintf(fw_line, sizeof(fw_line), "Requires FW %u.%u.%u, console has %u.%u.%u",
                     pf->req_fw_major, pf->req_fw_minor, pf->req_fw_micro,
                     pf->console_fw_major, pf->console_fw_minor, pf->console_fw_micro);
            fw_col = C_ROSE;
        } else if (pf->has_console_fw) {
            snprintf(fw_line, sizeof(fw_line), "Requires FW %u.%u.%u  •  Console has %u.%u.%u (OK)",
                     pf->req_fw_major, pf->req_fw_minor, pf->req_fw_micro,
                     pf->console_fw_major, pf->console_fw_minor, pf->console_fw_micro);
        } else {
            snprintf(fw_line, sizeof(fw_line), "Requires FW %u.%u.%u",
                     pf->req_fw_major, pf->req_fw_minor, pf->req_fw_micro);
            fw_col = C_SEC;
        }
    } else if (pf->has_console_fw) {
        snprintf(fw_line, sizeof(fw_line), "Console FW %u.%u.%u  •  %s",
                 pf->console_fw_major, pf->console_fw_minor, pf->console_fw_micro,
                 is_nup ? "Decrypted .nup (no CNMT version gate)" : "No RequiredSystemVersion in CNMT");
        fw_col = C_SEC;
    } else {
        snprintf(fw_line, sizeof(fw_line), "Not specified");
        fw_col = C_MUTED;
    }
    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 13.5f, vx, ry, bw - 186, fw_col, fw_line);
    ry += row_h;

    // 3. Size breakdown (Base / Update / DLC)
    ov_draw_text(c, OV_FONT_BOLD, 13.5f, rx, ry, C_MUTED, "Breakdown:");
    char sb[24], su[24], sd[24], bd_line[180];
    ov_format_bytes(pf->base_bytes, sb, sizeof(sb));
    ov_format_bytes(pf->update_bytes, su, sizeof(su));
    ov_format_bytes(pf->dlc_bytes, sd, sizeof(sd));
    snprintf(bd_line, sizeof(bd_line), "Base: %s   •   Update: %s   •   DLC (%d): %s",
             pf->base_bytes ? sb : "—",
             pf->update_bytes ? su : "—",
             pf->dlc_count,
             pf->dlc_bytes ? sd : "—");
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.5f, vx, ry, bw - 186, C_PRI, bd_line);
    ry += row_h;

    // 4. Storage space (with 128 MB headroom)
    ov_draw_text(c, OV_FONT_BOLD, 13.5f, rx, ry, C_MUTED, "Storage:");
    char sreq[24], sfree[24], sp_line[180];
    ov_format_bytes(pf->required_bytes + pf->headroom_bytes, sreq, sizeof(sreq));
    ov_format_bytes(pf->free_bytes, sfree, sizeof(sfree));
    snprintf(sp_line, sizeof(sp_line), "%s  •  Need ~%s (incl. 128 MB margin)  •  Free: %s",
             pf->storage_label[0] ? pf->storage_label : "NAND", sreq, sfree);
    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 13.5f, vx, ry, bw - 186, pf->space_ok ? C_EMERALD : C_ROSE, sp_line);
    ry += row_h;

    // 5. Keys status
    ov_draw_text(c, OV_FONT_BOLD, 13.5f, rx, ry, C_MUTED, "Keys:");
    if (!pf->needs_keys) {
        ov_draw_text(c, OV_FONT_REGULAR, 13.5f, vx, ry, C_SEC, "Not required (decrypted .nup container)");
    } else if (pf->keys_ok) {
        ov_draw_text(c, OV_FONT_BOLD, 13.5f, vx, ry, C_EMERALD, "prod.keys ready for decryption");
    } else {
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 13.5f, vx, ry, bw - 186, C_ROSE,
                              "MISSING — place keys at " OV_DEFAULT_KEYS_DISPLAY);
    }

    // Bottom status / warning / hard-blocker strip
    int sy = by + bh + 14;
    if (pf->hard_blocked) {
        ov_fill_rrect(c, bx, sy, bw, 76, 10.0f, (C_ROSE & 0x00FFFFFF) | 0x22000000);
        ov_stroke_rrect(c, bx, sy, bw, 76, 10.0f, 1.3f, (C_ROSE & 0x00FFFFFF) | 0xCC000000);
        ov_draw_text(c, OV_FONT_BOLD, 14.0f, bx + 16, sy + 12, C_ROSE, "INSTALLATION BLOCKED");
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.5f, bx + 16, sy + 38, bw - 32, C_PRI,
                              pf->hard_reason[0] ? pf->hard_reason : "Cannot install this file.");
        int cbx = btn(c, x + 28, y + h - 46, "B", "Close");
        if (pf->journal_pending) {
            cbx = btn(c, cbx + 6, y + h - 46, "Y", "Open Incomplete Ops");
        }
        {
            int tbx = cbx + 6;
            btn(c, tbx, y + h - 46, "L3", v->install_to_sd ? "Target: SD Card (HOME)" : "Target: NAND (HOME)");
            ov_touch_add(OV_HIT_TARGET, tbx - 4, y + h - 54, 260, 40, 0, 0, 0);
        }
    } else if (pf->warn_count > 0) {
        ov_fill_rrect(c, bx, sy, bw, 76, 10.0f, (C_AMBER & 0x00FFFFFF) | 0x1E000000);
        ov_stroke_rrect(c, bx, sy, bw, 76, 10.0f, 1.2f, (C_AMBER & 0x00FFFFFF) | 0xBB000000);
        ov_draw_text(c, OV_FONT_BOLD, 13.5f, bx + 16, sy + 10, C_AMBER,
                     "Preflight warnings (installation allowed with your confirmation):");
        for (int wi = 0; wi < pf->warn_count && wi < 2; wi++) {
            ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.0f, bx + 16, sy + 32 + wi * 20, bw - 32, C_PRI, pf->warns[wi]);
        }
        btn(c, x + 28, y + h - 46, "A", "Confirm & Install Anyway");
        int wbx = btn(c, x + 310, y + h - 46, "B", "Cancel");
        {
            int tbx = wbx + 6;
            btn(c, tbx, y + h - 46, "L3", v->install_to_sd ? "Target: SD Card" : "Target: NAND");
            ov_touch_add(OV_HIT_TARGET, tbx - 4, y + h - 54, 190, 40, 0, 0, 0);
        }
    } else {
        ov_fill_rrect(c, bx, sy, bw, 76, 10.0f, (C_EMERALD & 0x00FFFFFF) | 0x18000000);
        ov_stroke_rrect(c, bx, sy, bw, 76, 10.0f, 1.0f, (C_EMERALD & 0x00FFFFFF) | 0x88000000);
        ov_draw_text(c, OV_FONT_BOLD, 14.0f, bx + 16, sy + 10, C_EMERALD,
                     v->pending_is_queue ? "Batch install queue ready." : "All preflight checks passed.");
        char ad_line[160];
        snprintf(ad_line, sizeof(ad_line), "[X] Auto-delete source dump after verified install: %s",
                 v->pending_auto_delete ? "ON (frees NAND space)" : "OFF (keep source)");
        ov_draw_text(c, OV_FONT_BOLD, 13.5f, bx + 16, sy + 36,
                     v->pending_auto_delete ? C_AMBER : C_SEC, ad_line);
        int bxx = btn(c, x + 28, y + h - 46, "A", v->pending_is_queue ? "Start Queue Install" : "Install to HOME");
        bxx = btn(c, bxx + 6, y + h - 46, "X", v->pending_auto_delete ? "Auto-Delete: ON" : "Auto-Delete: OFF");
        bxx = btn(c, bxx + 6, y + h - 46, "B", "Cancel");
        {
            int tbx = bxx + 6;
            btn(c, tbx, y + h - 46, "L3", v->install_to_sd ? "Target: SD Card" : "Target: NAND");
            ov_touch_add(OV_HIT_TARGET, tbx - 4, y + h - 54, 190, 40, 0, 0, 0);
        }
    }
}

static void modal_post_nup(OvCanvas *c, const V2State *v) {
    touch_modal_begin(true);
    dim(c);
    int w = 840, h = 270, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    touch_modal_panel(x, y, w, h);
    ov_draw_text(c, OV_FONT_BOLD, 21.0f, x + 28, y + 20, C_EMERALD,
                 v->install_to_sd ? "Installed to HOME (SD Card)!" : "Installed to HOME (System Memory)!");
    // The auto-clear note (if appended by main.c) gets its own line so it is never ellipsized.
    static const char bl_tag[] = "FunctionBlackList auto-cleared";
    const char *bl_note = strstr(v->post_nup_msg, bl_tag);
    char base_msg[400];
    if (bl_note) {
        size_t bl_len = (size_t)(bl_note - v->post_nup_msg);
        while (bl_len > 0 && v->post_nup_msg[bl_len - 1] == ' ') bl_len--;
        if (bl_len >= sizeof(base_msg)) bl_len = sizeof(base_msg) - 1;
        memcpy(base_msg, v->post_nup_msg, bl_len);
        base_msg[bl_len] = '\0';
    } else {
        snprintf(base_msg, sizeof(base_msg), "%s", v->post_nup_msg);
    }
    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 15.5f, x + 28, y + 60, w - 56, C_PRI, base_msg);
    if (bl_note) {
        ov_draw_text(c, OV_FONT_BOLD, 14.0f, x + 28, y + 82, C_AMBER, bl_note);
    }
    int info_y = bl_note ? y + 108 : y + 96;
    if (v->post_nup_need_restart) {
        ov_draw_text(c, OV_FONT_BOLD, 14.5f, x + 28, info_y, C_AMBER,
                     "seedswap-sig v1.13.0 was deployed to SD:/kaihen/plugins/ — relaunch kaiHEN once before starting the game!");
    } else {
        ov_draw_text(c, OV_FONT_REGULAR, 14.5f, x + 28, info_y, C_SEC,
                     "You can return to the HOME menu and launch the game directly from System Memory.");
    }
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.5f, x + 28, y + 138, w - 56, C_MUTED, v->pending_nup_path);
    const char *fmt = ov_nup_format_label(v->pending_nup_fmt);
    char del_hint[160], keep_lbl[40], del_lbl[40];
    snprintf(del_hint, sizeof(del_hint),
             "Optional: press Y to delete the source %s from user:/project_spider/ and reclaim NAND space.", fmt);
    snprintf(keep_lbl, sizeof(keep_lbl), "Keep %s & Close", fmt);
    snprintf(del_lbl, sizeof(del_lbl), "Delete source %s", fmt);
    ov_draw_text(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 162, C_SEC, del_hint);
    btn(c, x + 28, y + h - 48, "A / B", keep_lbl);
    btn(c, x + 270, y + h - 48, "Y", del_lbl);
}

static void modal_confirm_home_remove(OvCanvas *c, const V2State *v) {
    touch_modal_begin(true);
    dim(c);
    int w = 780, h = 240, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    touch_modal_panel(x, y, w, h);
    ov_draw_text(c, OV_FONT_BOLD, 20.0f, x + 28, y + 20, C_ROSE, "Remove title from HOME?");
    int ridx = (v->pending_remove_home_idx >= 0 && v->pending_remove_home_idx < v->nup.home_count)
                   ? v->pending_remove_home_idx : v->home_sel;
    if (v->nup.home_count > 0 && ridx >= 0 && ridx < v->nup.home_count) {
        const OvHomeTitle *ht = &v->nup.home[ridx];
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 18.0f, x + 28, y + 62, w - 56, C_PRI, ht->name);
        char tid[64], sz[32];
        ov_format_bytes(ht->bytes, sz, sizeof(sz));
        snprintf(tid, sizeof(tid), "%016llX  •  %s  •  %s", (unsigned long long)ht->app_id, sz, ht->on_nand ? "System Memory" : "SD");
        ov_draw_text(c, OV_FONT_REGULAR, 14.5f, x + 28, y + 96, C_SEC, tid);
    }
    ov_draw_text(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 132, C_AMBER, "Removes the HOME icon and registered contents. Your save data is not deleted.");
    btn(c, x + 28, y + h - 48, "A", "Remove from HOME");
    btn(c, x + 260, y + h - 48, "B", "Cancel");
}


static void modal_blacklist(OvCanvas *c, const V2State *v) {
    touch_modal_begin(true);
    dim(c);
    const OvBlacklistStatus *bl = &v->bl_status;
    int w = 880, h = 420, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    touch_modal_panel(x, y, w, h);

    ov_draw_text(c, OV_FONT_BOLD, 21.0f, x + 28, y + 20, C_AMBER, "Switch 2 FunctionBlackList Patcher");
    ov_draw_text(c, OV_FONT_REGULAR, 13.5f, x + 28, y + 48, C_SEC,
                 "Unblocks Launch-blacklisted base games (v0) without requiring a game update.");

    // Status box
    int bx = x + 28, by = y + 78, bw = w - 56, bh = 124;
    ov_fill_rrect(c, bx, by, bw, bh, 10.0f, ov_rgba(255, 255, 255, 6));
    ov_stroke_rrect(c, bx, by, bw, bh, 10.0f, 1.0f, C_BORDER);

    char line[200];
    if (bl->sysdata_ok) {
        snprintf(line, sizeof(line), "System Data (0400000000000828):  v%llu  •  %d blocked entries (%llu B)",
                 (unsigned long long)bl->sysdata_version, bl->sysdata_records,
                 (unsigned long long)bl->sysdata_bytes);
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.5f, bx + 16, by + 16, bw - 32, C_PRI, line);
    } else {
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.5f, bx + 16, by + 16, bw - 32, C_ROSE,
                              "System Data (0400000000000828):  Could not read blacklist.json");
    }

    if (!bl->bcat_save_found) {
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.5f, bx + 16, by + 48, bw - 32, C_ROSE,
                              "BCAT Cache (8000000000010005):  Save not found on console");
    } else if (bl->bcat_open_busy) {
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.5f, bx + 16, by + 48, bw - 32, C_AMBER,
                              "BCAT Cache (8000000000010005):  Busy (held by system) — reboot & retry");
    } else if (bl->bcat_has_file) {
        const char *tag = bl->bcat_is_cleared ? "ACTIVE — CLEARED"
                        : bl->bcat_is_active  ? "ACTIVE OVERRIDE"
                        : "Inactive (older than System Data)";
        snprintf(line, sizeof(line), "BCAT Cache (040000000000102E):  v%llu  •  %d entries  •  %s",
                 (unsigned long long)bl->bcat_version, bl->bcat_records, tag);
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.5f, bx + 16, by + 48, bw - 32,
                              bl->bcat_is_cleared ? C_EMERALD : C_CYAN, line);
    } else {
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.5f, bx + 16, by + 48, bw - 32, C_SEC,
                              "BCAT Cache (040000000000102E):  No blacklist.json (System Data is active)");
    }

    if (bl->backup_exists) {
        if (bl->backup_was_absent) {
            snprintf(line, sizeof(line), "SD Backup:  Original state saved (BCAT had no blacklist.json)");
        } else {
            snprintf(line, sizeof(line), "SD Backup:  Original BCAT blacklist saved (%llu B) — ready to restore",
                     (unsigned long long)bl->backup_bytes);
        }
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.5f, bx + 16, by + 80, bw - 32, C_EMERALD, line);
    } else {
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.5f, bx + 16, by + 80, bw - 32, C_MUTED,
                              "SD Backup:  Not created yet (auto-saved to sdmc:/switch/ouncevault/blacklist_backup/)");
    }

    // Explanation lines
    char next_line[200];
    if (bl->sysdata_ok) {
        snprintf(next_line, sizeof(next_line),
                 "• Writes an empty blacklist (v%llu, compatibility_version 1) to BCAT & updates files.meta.",
                 (unsigned long long)bl->next_version);
    } else {
        snprintf(next_line, sizeof(next_line),
                 "• Writes an empty blacklist to the BCAT delivery cache & updates files.meta.");
    }
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 220, w - 56, C_PRI, next_line);
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 248, w - 56, C_SEC,
                          "• Backs up the original BCAT save to sdmc:/switch/ouncevault/blacklist_backup/ before first edit.");
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 276, w - 56, C_AMBER,
                          "• Requires 1 full Switch 2 reboot after clearing or restoring so sdb reloads the list.");
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.5f, x + 28, y + 306, w - 56, C_MUTED,
                          "• Safe for offline consoles. Use Restore Backup anytime to undo.");

    int bx_btn = x + 28;
    int by_btn = y + h - 48;
    if (bl->sysdata_ok && bl->bcat_save_found) {
        bx_btn = btn(c, bx_btn, by_btn, "A", bl->bcat_is_cleared ? "Re-apply Empty List" : "Clear Blacklist");
        bx_btn += 12;
    }
    if (bl->backup_exists && bl->bcat_save_found) {
        bx_btn = btn(c, bx_btn, by_btn, "X", "Restore Backup");
        bx_btn += 12;
    }
    btn(c, bx_btn, by_btn, "B", "Cancel");
}

static void modal_confirm_fwd(OvCanvas *c, const V2State *v) {
    touch_modal_begin(true);
    dim(c);
    const OvFwdApp *a = &v->pending_fwd_app;
    const OvFwdOptions *o = &v->pending_fwd_opts;
    const OvFwdState *fs = &v->fwd;
    const OvDonor *dn = (fs->donor_count > 0 && fs->donor_sel >= 0 && fs->donor_sel < fs->donor_count)
                            ? &fs->donors[fs->donor_sel] : NULL;

    int w = 900, h = 448, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    touch_modal_panel(x, y, w, h);

    bool can_home = (dn && dn->sw2 && dn->has_codeinfo && v->nup.keys_present);
    bool hard_block = (!a->valid_nro || a->has_spaces || !dn || !dn->sw2);

    ov_draw_text(c, OV_FONT_BOLD, 21.0f, x + 28, y + 20, C_EMERALD,
                 can_home ? "Install .nro Forwarder to Switch 2 HOME" : "Build Switch 2 .nro Forwarder (.nsp)");
    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 17.5f, x + 28, y + 54, w - 56, C_PRI, a->title);

    // Metadata box
    int bx = x + 28, by = y + 86, bw = w - 56, bh = 158;
    ov_fill_rrect(c, bx, by, bw, bh, 10.0f, ov_rgba(255, 255, 255, 6));
    ov_stroke_rrect(c, bx, by, bw, bh, 10.0f, 1.0f, C_BORDER);

    char l1[240], l2[240], l3[240], l4[240], sz[32];
    ov_format_bytes(a->size, sz, sizeof(sz));
    snprintf(l1, sizeof(l1), "Target .nro:  sdmc:%s  (%s)", a->sd_path, sz);
    snprintf(l2, sizeof(l2), "Metadata:    Author: %s  •  Ver: %s  •  Icon: %s",
             a->author[0] ? a->author : "Homebrew",
             a->version[0] ? a->version : "1.0.0",
             a->has_icon ? "Embedded 256x256 JPEG" : "Auto-generated fallback");
    snprintf(l3, sizeof(l3), "Title ID:     %016llX  (Switch 2 native 04... — press Y to randomize)",
             (unsigned long long)o->title_id);
    if (dn && dn->sw2) {
        snprintf(l4, sizeof(l4), "SW2 Donor:   %.52s (%016llX)  •  %s",
                 dn->label, (unsigned long long)dn->host_pid,
                 dn->has_codeinfo ? "codeinfo.bin OK" : "no codeinfo.bin");
    } else {
        snprintf(l4, sizeof(l4), "SW2 Donor:   MISSING — need a Switch 2 (04...) game host on console");
    }

    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, bx + 16, by + 14, bw - 32, a->has_spaces ? C_ROSE : C_PRI, l1);
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, bx + 16, by + 48, bw - 32, C_SEC, l2);
    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 14.0f, bx + 16, by + 82, bw - 32, C_CYAN, l3);
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, bx + 16, by + 116, bw - 32,
                          (dn && dn->sw2 && dn->has_codeinfo) ? C_EMERALD : C_AMBER, l4);

    // Options row
    int oy = y + 260;
    char opt1[64], opt2[64];
    snprintf(opt1, sizeof(opt1), "[X] Skip User Select: %s", o->no_user_select ? "ON" : "OFF");
    snprintf(opt2, sizeof(opt2), "[L] Return to hbmenu on exit: %s", o->return_to_menu ? "ON" : "OFF");
    ov_draw_text(c, OV_FONT_BOLD, 14.0f, x + 28, oy, o->no_user_select ? C_EMERALD : C_SEC, opt1);
    ov_draw_text(c, OV_FONT_BOLD, 14.0f, x + 310, oy, o->return_to_menu ? C_CYAN : C_SEC, opt2);
    ov_touch_add_key(x + 24, oy - 8, 276, 36, OV_KEY_X);
    ov_touch_add_key(x + 306, oy - 8, 300, 36, OV_KEY_L);
    if (fs->donor_count > 1) {
        ov_draw_text_right(c, OV_FONT_BOLD, 13.5f, x + w - 28, oy, C_AMBER, "[R] Switch Donor");
        ov_touch_add_key(x + w - 190, oy - 8, 166, 36, OV_KEY_R);
    }

    // Status / readiness line
    int sy = y + 298;
    if (!a->valid_nro) {
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 14.5f, x + 28, sy, w - 56, C_ROSE,
                              "Blocked: Selected file is not a valid NRO0 binary.");
    } else if (a->has_spaces) {
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 14.5f, x + 28, sy, w - 56, C_ROSE,
                              "Blocked: Path contains spaces. Rename folder/file without spaces first.");
    } else if (!dn || !dn->sw2) {
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 14.5f, x + 28, sy, w - 56, C_ROSE,
                              "Blocked: No Switch 2 (04...) RSA-3072 donor main.npdm found.");
    } else if (!can_home) {
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 14.0f, x + 28, sy, w - 56, C_AMBER,
                              !v->nup.keys_present
                                  ? "SD:/switch/prod.keys missing: will build verified .nsp to SD only (needed for HOME install)."
                                  : "Donor lacks codeinfo.bin: will build verified .nsp to SD only (press Y on tab to harvest).");
    } else {
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 14.5f, x + 28, sy, w - 56, C_EMERALD,
                              "Ready: Builds verified Switch 2 forwarder .nsp & installs directly to HOME (NAND).");
    }

    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.0f, x + 28, sy + 30, w - 56, C_MUTED,
                          "Uses embedded ounce-hbloader (native Switch 2 RAM/GPU/6-core). Keep console offline.");

    int bx_btn = x + 28, by_btn = y + h - 48;
    if (!hard_block) {
        bx_btn = btn(c, bx_btn, by_btn, "A", can_home ? "Build & Install to HOME" : "Build .nsp to SD");
        bx_btn += 14;
    }
    bx_btn = btn(c, bx_btn, by_btn, "Y", "New Title ID");
    bx_btn += 14;
    btn(c, bx_btn, by_btn, "B", "Cancel");
}


// ---------------- kaiHEN: Install Mods sub-view ----------------
static void draw_install_mods(OvCanvas *c, const V2State *v, int lx, int ly, int lw) {
    const OvModInstallState *mi = &v->modinst;
    ov_draw_text(c, OV_FONT_BOLD, 14.5f, lx + 20, ly + 14, C_PRI, "Staged Mods");
    ov_draw_text_right(c, OV_FONT_REGULAR, 13.0f, lx + lw - 20, ly + 16, C_SEC,
                       "A: Install  •  Y: Rescan  •  ZL/ZR: View");
    if (mi->count == 0) {
        ov_draw_text_center(c, OV_FONT_BOLD, 18.0f, lx + lw / 2, ly + 190, C_AMBER, "No staged mods found");
        ov_draw_text_center(c, OV_FONT_REGULAR, 14.5f, lx + lw / 2, ly + 226, C_SEC,
                            "Copy a mod .zip or extracted folder over USB-C (OpenMTP) into:");
        ov_draw_text_center(c, OV_FONT_BOLD, 15.0f, lx + lw / 2, ly + 252, C_PRI, "1: Project Spider (NAND)  >  mods");
        ov_draw_text_center(c, OV_FONT_REGULAR, 14.0f, lx + lw / 2, ly + 280, C_SEC,
                            "or on SD: sdmc:/switch/ouncevault/mods/   /   sdmc:/mods/");
        ov_draw_text_center(c, OV_FONT_REGULAR, 13.5f, lx + lw / 2, ly + 312, C_MUTED,
                            "Supported: atmosphere/contents/<TID>/romfs, kaihen/contents/<TID>/..., <TID>/romfs, raw romfs/ (pick game)");
        return;
    }
    for (int r = 0; r < 7; r++) {
        int idx = mi->scroll + r;
        if (idx < 0 || idx >= mi->count) break;
        const OvStagedMod *m = &mi->items[idx];
        int im_lh = get_content_rect().h - 70;
        int im_step = (im_lh >= 478) ? 62 : ((im_lh >= 448) ? 58 : 54);
        int im_rows = (im_lh - 48) / im_step;
        if (r >= im_rows) break;
        int ry = ly + 44 + r * im_step;
        bool sel = (idx == mi->sel);
        ov_touch_add(OV_HIT_ROW, lx + 12, ry, lw - 24, 54, idx, OV_LIST_MODINST, 0);
        if (sel) {
            ov_fill_rrect(c, lx + 12, ry, lw - 24, 54, 10.0f, ov_rgb(0x23, 0x3A, 0x2B));
            ov_stroke_rrect(c, lx + 12, ry, lw - 24, 54, 10.0f, 1.4f, ov_rgba(0x7A, 0xC2, 0x83, 190));
            ov_fill_rrect(c, lx + 16, ry + 9, 4, 36, 2.0f, C_EMERALD);
        } else {
            ov_fill_rrect(c, lx + 12, ry, lw - 24, 54, 10.0f, ov_rgba(255, 255, 255, 6));
        }
        uint32_t tc = m->is_zip ? C_PURPLE : C_CYAN;
        ov_fill_rrect(c, lx + 26, ry + 10, 62, 34, 8.0f, (tc & 0x00FFFFFF) | 0x22000000);
        ov_stroke_rrect(c, lx + 26, ry + 10, 62, 34, 8.0f, 1.0f, (tc & 0x00FFFFFF) | 0xAA000000);
        ov_draw_text_center(c, OV_FONT_BOLD, 12.0f, lx + 57, ry + 20, tc, m->is_zip ? "ZIP" : "DIR");

        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 16.0f, lx + 102, ry + 7, 600, C_PRI, m->name);
        char sz[32], meta[300];
        ov_format_bytes(m->is_zip ? m->size : m->unpacked, sz, sizeof(sz));
        char tgt[200];
        if (!m->valid) snprintf(tgt, sizeof(tgt), "%s", m->note[0] ? m->note : "Unrecognised layout");
        else if (m->needs_game_pick) snprintf(tgt, sizeof(tgt), "Pick game");
        else if (m->multi_tid) snprintf(tgt, sizeof(tgt), "%s + more TIDs", m->tid_hex);
        else if (m->game_name[0]) snprintf(tgt, sizeof(tgt), "%s (%s)", m->game_name, m->tid_hex);
        else snprintf(tgt, sizeof(tgt), "%s (not on HOME)", m->tid_hex);
        snprintf(meta, sizeof(meta), "%s  •  %s  •  %d file(s)  •  %s",
                 m->src_label, sz, m->files, tgt);
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.5f, lx + 102, ry + 31, 760, m->valid ? C_SEC : C_ROSE, meta);

        int rpx = lx + lw - 24;
        if (!m->valid) rpx -= pill(c, rpx, ry + 12, "INVALID", C_ROSE) + 8;
        else if (m->needs_game_pick) rpx -= pill(c, rpx, ry + 12, "PICK GAME", C_AMBER) + 8;
        if (m->has_cheats) rpx -= pill(c, rpx, ry + 12, "CHEATS", C_PURPLE) + 8;
        if (m->has_exefs) rpx -= pill(c, rpx, ry + 12, "EXEFS", C_CYAN) + 8;
        if (m->has_romfs) pill(c, rpx, ry + 12, "ROMFS", C_EMERALD);
    }
}

static void modal_mod_confirm(OvCanvas *c, const V2State *v) {
    touch_modal_begin(true);
    dim(c);
    int w = 860, h = 330, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    touch_modal_panel(x, y, w, h);
    const OvModInstallState *mi = &v->modinst;
    ov_draw_text(c, OV_FONT_BOLD, 20.0f, x + 28, y + 20, C_PRI, "Install LayeredFS Mod?");
    if (mi->sel >= 0 && mi->sel < mi->count) {
        const OvStagedMod *m = &mi->items[mi->sel];
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 17.0f, x + 28, y + 60, w - 56, C_CYAN, m->name);
        char a[32], b[32], line[240];
        ov_format_bytes(m->unpacked, a, sizeof(a));
        ov_format_bytes(v->fs.sd_info.free_bytes, b, sizeof(b));
        snprintf(line, sizeof(line), "%s  •  %d file(s)  •  %s unpacked  •  SD free: %s",
                 m->is_zip ? "ZIP archive" : "Folder", m->files, a, b);
        ov_draw_text(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 92, C_SEC, line);
        snprintf(line, sizeof(line), "Target: sdmc:/kaihen/contents/%s/%s",
                 v->mod_target_tid, m->multi_tid ? "  (multi-TID mod: each TID kept unless changed)" : "");
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 120, w - 56, C_PRI, line);
        if (v->mod_target_name[0])
            ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 146, w - 56, C_EMERALD, v->mod_target_name);
        ov_draw_text(c, OV_FONT_REGULAR, 13.5f, x + 28, y + 180, C_SEC,
                     "Files are copied into romfs/ exefs/ cheats/. SeedSwap files are never overwritten.");
        ov_draw_text(c, OV_FONT_REGULAR, 13.5f, x + 28, y + 204, C_SEC,
                     "An install record is saved so the mod can be uninstalled cleanly later.");
        if (m->note[0]) ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.0f, x + 28, y + 230, w - 56, C_AMBER, m->note);
    }
    int bx = btn(c, x + 28, y + h - 48, "A", "Install");
    bx = btn(c, bx + 10, y + h - 48, "X", "Choose Another Game");
    btn(c, bx + 10, y + h - 48, "B", "Cancel");
}

static void modal_mod_pick(OvCanvas *c, const V2State *v) {
    touch_modal_begin(true);
    dim(c);
    int w = 900, h = 520, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    touch_modal_panel(x, y, w, h);
    ov_draw_text(c, OV_FONT_BOLD, 20.0f, x + 28, y + 18, C_PRI, "Select HOME Game for this Mod");
    const OvModInstallState *mi = &v->modinst;
    if (mi->sel >= 0 && mi->sel < mi->count)
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 50, w - 56, C_SEC, mi->items[mi->sel].name);
    if (v->nup.home_count == 0) {
        ov_draw_text_center(c, OV_FONT_BOLD, 17.0f, x + w / 2, y + 230, C_AMBER, "No games installed on HOME");
    }
    const int vis = 7;
    ov_touch_add(OV_HIT_SCROLL, x, y + 76, w, vis * 54 + 8, 54, OV_LIST_MOD_PICK, 0);
    for (int r = 0; r < vis; r++) {
        int i = v->mod_pick_scroll + r;
        if (i < 0 || i >= v->nup.home_count) break;
        const OvHomeTitle *t = &v->nup.home[i];
        int ry = y + 82 + r * 54;
        bool sel = (i == v->mod_pick_sel);
        ov_touch_add(OV_HIT_ROW, x + 16, ry, w - 32, 48, i, OV_LIST_MOD_PICK, 0);
        if (sel) {
            ov_fill_rrect(c, x + 16, ry, w - 32, 48, 10.0f, ov_rgb(0x23, 0x3A, 0x2B));
            ov_stroke_rrect(c, x + 16, ry, w - 32, 48, 10.0f, 1.4f, ov_rgba(0x7A, 0xC2, 0x83, 190));
        } else {
            ov_fill_rrect(c, x + 16, ry, w - 32, 48, 10.0f, ov_rgba(255, 255, 255, 6));
        }
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 16.0f, x + 32, ry + 13, 560, C_PRI, t->name);
        char tid[24];
        snprintf(tid, sizeof(tid), "%016llX", (unsigned long long)t->app_id);
        ov_draw_text_right(c, OV_FONT_REGULAR, 14.0f, x + w - 32, ry + 15, C_SEC, tid);
    }
    int bx = btn(c, x + 28, y + h - 44, "A", "Select");
    btn(c, bx + 10, y + h - 44, "B", "Cancel");
}

static void modal_mod_post(OvCanvas *c, const V2State *v) {
    touch_modal_begin(true);
    dim(c);
    int w = 860, h = 260, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    touch_modal_panel(x, y, w, h);
    ov_draw_text(c, OV_FONT_BOLD, 20.0f, x + 28, y + 20, C_EMERALD, "Mod Installed");
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.5f, x + 28, y + 62, w - 56, C_PRI, v->mod_result_msg);
    if (v->mod_last_source_exists) {
        char line[300];
        snprintf(line, sizeof(line), "Delete the source %s '%s' from the drop folder to free space?",
                 v->mod_last_installed.is_zip ? "archive" : "folder", v->mod_last_installed.name);
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 100, w - 56, C_AMBER, line);
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.0f, x + 28, y + 126, w - 56, C_SEC, v->mod_last_installed.path);
    }
    int bx = btn(c, x + 28, y + h - 48, "A / B", "Keep Source");
    if (v->mod_last_source_exists) btn(c, bx + 10, y + h - 48, "Y", "Delete Source");
}

static void modal_confirm_mod_uninstall(OvCanvas *c, const V2State *v) {
    touch_modal_begin(true);
    dim(c);
    int w = 820, h = 260, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    touch_modal_panel(x, y, w, h);
    ov_draw_text(c, OV_FONT_BOLD, 20.0f, x + 28, y + 20, C_ROSE, "Uninstall Mod?");
    const OvKaihenState *kh = &v->kaihen;
    if (kh->mod_sel >= 0 && kh->mod_sel < kh->mod_count) {
        const OvKhMod *m = &kh->mods[kh->mod_sel];
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 17.0f, x + 28, y + 62, w - 56, C_PRI, m->title_name);
        char line[200];
        snprintf(line, sizeof(line), "%s  •  %d OunceVault install record(s)", m->tid_hex,
                 ov_modinst_manifest_count(m->tid_hex));
        ov_draw_text(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 94, C_SEC, line);
    }
    ov_draw_text(c, OV_FONT_REGULAR, 13.5f, x + 28, y + 128, C_SEC,
                 "Only files recorded when the mod was installed are deleted.");
    ov_draw_text(c, OV_FONT_REGULAR, 13.5f, x + 28, y + 152, C_SEC,
                 "SeedSwap files and manually copied mods are never touched.");
    int bx = btn(c, x + 28, y + h - 48, "A", "Uninstall");
    btn(c, bx + 10, y + h - 48, "B", "Cancel");
}

// ---------------- tab: kaiHEN Plugins & LayeredFS Mods ----------------
static void draw_kaihen(OvCanvas *c, const V2State *v) {
    const OvKaihenState *kh = &v->kaihen;
    int sv = v->modinst.subview;
    OvLayoutRect cr = get_content_rect();
    int top_h = 58;
    card(c, cr.x, cr.y, cr.w, top_h);
    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 17.0f, cr.x + 20, cr.y + 8, cr.w - 360, C_PRI,
#ifdef OV_SWITCH1
                 sv == 2 ? "Install LayeredFS Mods (ZIP or folder)"
                 : sv == 1 ? "Atmosphere LayeredFS Mods (sdmc:/atmosphere/contents/)"
                           : "Atmosphere Sysmodules (sdmc:/atmosphere/contents/)");
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.5f, cr.x + 20, cr.y + 34, cr.w - 360, C_SEC,
                 sv == 2 ? "Drop mods into SD: sdmc:/switch/ouncevault/mods/ or sdmc:/mods/"
                 : sv == 1 ? "Toggles romfs/ and exefs/ folders in sdmc:/atmosphere/contents/."
                           : "Toggles flags/boot2.flag for sysmodule boot auto-start (reboot to apply).");
#else
                 sv == 2 ? "Install LayeredFS Mods (ZIP or folder)"
                 : sv == 1 ? "kaiHEN LayeredFS Mods (sdmc:/kaihen/contents/)"
                           : "kaiHEN Background Plugins (sdmc:/kaihen/plugins/)");
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.5f, cr.x + 20, cr.y + 34, cr.w - 360, C_SEC,
                 sv == 2 ? "Drop mods via USB-C into user:/project_spider/mods/  •  or SD: sdmc:/switch/ouncevault/mods/ , sdmc:/mods/"
                 : sv == 1 ? "Toggles user romfs/ and exefs/ folders only — SeedSwap files are never touched."
                           : "Toggles flags/manual.flag for boot auto-start. Status from plugin-status.txt.");
#endif

    int px = cr.x + cr.w - 18;
    char pcnt[40], mcnt[40], icnt[40];
    snprintf(icnt, sizeof(icnt), "Install: %d", v->modinst.count);
    snprintf(mcnt, sizeof(mcnt), "Mods: %d", kh->mod_count);
    snprintf(pcnt, sizeof(pcnt), "Plugins: %d", kh->plugin_count);
    {
        int pw;
        pw = pill(c, px, cr.y + 14, icnt, sv == 2 ? C_AMBER : C_MUTED);
        ov_touch_add(OV_HIT_SUBTAB, px - pw, cr.y + 10, pw, 38, 2, OV_SUB_KAIHEN, 0);
        px -= pw + 10;
        pw = pill(c, px, cr.y + 14, mcnt, sv == 1 ? C_EMERALD : C_MUTED);
        ov_touch_add(OV_HIT_SUBTAB, px - pw, cr.y + 10, pw, 38, 1, OV_SUB_KAIHEN, 0);
        px -= pw + 10;
        pw = pill(c, px, cr.y + 14, pcnt, sv == 0 ? C_CYAN : C_MUTED);
        ov_touch_add(OV_HIT_SUBTAB, px - pw, cr.y + 10, pw, 38, 0, OV_SUB_KAIHEN, 0);
    }

    int lx = cr.x, ly = cr.y + top_h + 12, lw = cr.w, lh = cr.h - top_h - 12;
    int kh_step = (lh >= 478) ? 62 : ((lh >= 448) ? 58 : 54);
    int kh_rows = (lh - 48) / kh_step;
    if (kh_rows > 7) kh_rows = 7;
    if (kh_rows < 5) kh_rows = 5;
    card(c, lx, ly, lw, lh);
    ov_touch_add(OV_HIT_SCROLL, lx, ly, lw, lh, 62, sv == 2 ? OV_LIST_MODINST : (sv == 1 ? OV_LIST_KH_MODS : OV_LIST_KH_PLUGINS), 0);

    if (sv == 2) {
        draw_install_mods(c, v, lx, ly, lw);
    } else if (sv == 0) {
#ifdef OV_SWITCH1
        ov_draw_text(c, OV_FONT_BOLD, 14.5f, lx + 20, ly + 14, C_PRI, "Installed Atmosphere Sysmodules");
        ov_draw_text_right(c, OV_FONT_REGULAR, 13.0f, lx + lw - 20, ly + 16, C_SEC, "A: Toggle boot2.flag  •  X: LayeredFS Mods");
        if (kh->plugin_count == 0) {
            ov_draw_text_center(c, OV_FONT_BOLD, 18.0f, lx + lw / 2, ly + 210, C_AMBER, "No sysmodules found in sdmc:/atmosphere/contents/");
#else
        ov_draw_text(c, OV_FONT_BOLD, 14.5f, lx + 20, ly + 14, C_PRI, "Installed kaiHEN Plugins");
        ov_draw_text_right(c, OV_FONT_REGULAR, 13.0f, lx + lw - 20, ly + 16, C_SEC, "A: Toggle Boot Auto-Start  •  X: LayeredFS Mods");
        if (kh->plugin_count == 0) {
            ov_draw_text_center(c, OV_FONT_BOLD, 18.0f, lx + lw / 2, ly + 210, C_AMBER, "No plugins found in sdmc:/kaihen/plugins/");
#endif
            return;
        }
        for (int r = 0; r < kh_rows; r++) {
            int idx = kh->plugin_scroll + r;
            if (idx < 0 || idx >= kh->plugin_count) break;
            const OvKhPlugin *pl = &kh->plugins[idx];
            int ry = ly + 44 + r * kh_step;
            bool sel = (idx == kh->plugin_sel);
            ov_touch_add(OV_HIT_ROW, lx + 12, ry, lw - 24, 54, idx, OV_LIST_KH_PLUGINS, 0);
            if (sel) {
                ov_fill_rrect(c, lx + 12, ry, lw - 24, 54, 10.0f, ov_rgb(0x23, 0x3A, 0x2B));
                ov_stroke_rrect(c, lx + 12, ry, lw - 24, 54, 10.0f, 1.4f, ov_rgba(0x7A, 0xC2, 0x83, 190));
                ov_fill_rrect(c, lx + 16, ry + 9, 4, 36, 2.0f, C_EMERALD);
            } else {
                ov_fill_rrect(c, lx + 12, ry, lw - 24, 54, 10.0f, ov_rgba(255, 255, 255, 6));
            }
            uint32_t bc = pl->boot_enabled ? C_EMERALD : C_ROSE;
            ov_fill_rrect(c, lx + 26, ry + 10, 62, 34, 8.0f, (bc & 0x00FFFFFF) | 0x22000000);
            ov_stroke_rrect(c, lx + 26, ry + 10, 62, 34, 8.0f, 1.0f, (bc & 0x00FFFFFF) | 0xAA000000);
            ov_draw_text_center(c, OV_FONT_BOLD, 12.0f, lx + 57, ry + 20, bc, pl->boot_enabled ? "ON" : "OFF");

            ov_draw_text_ellipsis(c, OV_FONT_BOLD, 16.0f, lx + 102, ry + 7, 640, C_PRI, pl->display_name);
            char meta[240];
            snprintf(meta, sizeof(meta), "%s  •  Live: %s%s%s",
                     pl->name, pl->live_status,
                     pl->description[0] ? "  •  " : "", pl->description);
            ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.5f, lx + 102, ry + 31, 780, C_SEC, meta);

            int rpx = lx + lw - 24;
            if (pl->is_critical) rpx -= pill(c, rpx, ry + 12, "CRITICAL SIG", C_AMBER) + 8;
            pill(c, rpx, ry + 12, pl->boot_enabled ? "AUTO-START" : "MANUAL", bc);
        }
    } else {
        ov_draw_text(c, OV_FONT_BOLD, 14.5f, lx + 20, ly + 14, C_PRI, "LayeredFS Title Entries");
        ov_draw_text_right(c, OV_FONT_REGULAR, 13.0f, lx + lw - 20, ly + 16, C_SEC, "A: Toggle User Mod  •  X: Uninstall  •  ZL/ZR: View");
        if (kh->mod_count == 0) {
            ov_draw_text_center(c, OV_FONT_BOLD, 18.0f, lx + lw / 2, ly + 210, C_AMBER, "No entries in sdmc:/kaihen/contents/");
            return;
        }
        for (int r = 0; r < kh_rows; r++) {
            int idx = kh->mod_scroll + r;
            if (idx < 0 || idx >= kh->mod_count) break;
            const OvKhMod *m = &kh->mods[idx];
            int ry = ly + 44 + r * kh_step;
            bool sel = (idx == kh->mod_sel);
            ov_touch_add(OV_HIT_ROW, lx + 12, ry, lw - 24, 54, idx, OV_LIST_KH_MODS, 0);
            if (sel) {
                ov_fill_rrect(c, lx + 12, ry, lw - 24, 54, 10.0f, ov_rgb(0x23, 0x3A, 0x2B));
                ov_stroke_rrect(c, lx + 12, ry, lw - 24, 54, 10.0f, 1.4f, ov_rgba(0x7A, 0xC2, 0x83, 190));
                ov_fill_rrect(c, lx + 16, ry + 9, 4, 36, 2.0f, C_EMERALD);
            } else {
                ov_fill_rrect(c, lx + 12, ry, lw - 24, 54, 10.0f, ov_rgba(255, 255, 255, 6));
            }
            uint32_t bc = !m->has_user_mod ? C_MUTED : (m->mod_enabled ? C_EMERALD : C_ROSE);
            const char *bl = !m->has_user_mod ? "SYS" : (m->mod_enabled ? "ON" : "OFF");
            ov_fill_rrect(c, lx + 26, ry + 10, 62, 34, 8.0f, (bc & 0x00FFFFFF) | 0x22000000);
            ov_stroke_rrect(c, lx + 26, ry + 10, 62, 34, 8.0f, 1.0f, (bc & 0x00FFFFFF) | 0xAA000000);
            ov_draw_text_center(c, OV_FONT_BOLD, 12.0f, lx + 57, ry + 20, bc, bl);

            ov_draw_text_ellipsis(c, OV_FONT_BOLD, 16.0f, lx + 102, ry + 7, 640, C_PRI, m->title_name);
            char meta[220];
            snprintf(meta, sizeof(meta), "%s  •  romfs: %s  •  exefs: %s%s",
                     m->tid_hex,
                     m->has_romfs_on ? "ON" : (m->has_romfs_off ? "OFF" : "—"),
                     m->has_exefs_on ? "ON" : (m->has_exefs_off ? "OFF" : "—"),
                     m->has_seedswap ? "  •  SeedSwap protected" : "");
            ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.5f, lx + 102, ry + 31, 780, C_SEC, meta);

            int rpx = lx + lw - 24;
            if (m->has_seedswap) rpx -= pill(c, rpx, ry + 12, "SEEDSWAP", C_CYAN) + 8;
            if (m->has_user_mod) pill(c, rpx, ry + 12, m->mod_enabled ? "MOD ACTIVE" : "MOD DISABLED", bc);
        }
    }
}

static uint32_t save_src_color(const OvSaveFound *f) {
    if (f->is_orphan) return C_ROSE;
    switch (f->source) {
    case OV_SAVE_SRC_SYS_NAND:   return C_CYAN;
    case OV_SAVE_SRC_JKSV:       return C_EMERALD;
    case OV_SAVE_SRC_CHECKPOINT: return C_PURPLE;
    case OV_SAVE_SRC_SD:         return C_AMBER;
    case OV_SAVE_SRC_NAND_MTP:
    default:                     return C_CYAN;
    }
}

static void draw_save_found_rows(OvCanvas *c, const OvSaveFound *arr, int count,
                                 int sel_idx, int scroll, int bx, int by, int bw,
                                 const char *action_pill, uint32_t action_col, int touch_list) {
    const int vis = 5;
    for (int r = 0; r < vis; r++) {
        int i = scroll + r;
        if (i < 0 || i >= count) break;
        const OvSaveFound *f = &arr[i];
        int ry = by + 40 + r * 58;
        bool sel = (i == sel_idx);
        ov_touch_add(OV_HIT_ROW, bx + 10, ry, bw - 20, 52, i, touch_list, 0);

        if (sel) {
            ov_fill_rrect(c, bx + 10, ry, bw - 20, 52, 9.0f, ov_rgb(0x23, 0x3A, 0x2B));
            ov_stroke_rrect(c, bx + 10, ry, bw - 20, 52, 9.0f, 1.3f, (action_col & 0x00FFFFFF) | 0xCC000000);
            ov_fill_rrect(c, bx + 14, ry + 8, 4, 36, 2.0f, action_col);
        } else {
            ov_fill_rrect(c, bx + 10, ry, bw - 20, 52, 9.0f, ov_rgba(255, 255, 255, 6));
        }

        // Source tag badge on the left
        uint32_t sc = save_src_color(f);
        ov_fill_rrect(c, bx + 24, ry + 10, 78, 32, 7.0f, (sc & 0x00FFFFFF) | 0x24000000);
        ov_stroke_rrect(c, bx + 24, ry + 10, 78, 32, 7.0f, 1.0f, (sc & 0x00FFFFFF) | 0xAA000000);
        ov_draw_text_center(c, OV_FONT_BOLD, 11.5f, bx + 63, ry + 19, sc, f->source_tag);

        int tx = bx + 112;
        if (f->is_match) {
            ov_fill_rrect(c, tx, ry + 12, 58, 28, 7.0f, (C_EMERALD & 0x00FFFFFF) | 0x2A000000);
            ov_stroke_rrect(c, tx, ry + 12, 58, 28, 7.0f, 1.0f, C_EMERALD);
            ov_draw_text_center(c, OV_FONT_BOLD, 11.0f, tx + 29, ry + 19, C_EMERALD, "MATCH");
            tx += 66;
        }

        int right_reserve = sel ? 150 : 28;
        int avail_w = (bx + bw - right_reserve) - tx;
        if (avail_w < 120) avail_w = 120;

        char line1[200];
        if (f->app_id != 0 && !f->is_sys_nand) {
            snprintf(line1, sizeof(line1), "%.100s  (%016llX)", f->display_name, (unsigned long long)f->app_id);
        } else {
            snprintf(line1, sizeof(line1), "%.127s", f->display_name);
        }
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 14.5f, tx, ry + 6, avail_w, sel ? C_PRI : C_PRI, line1);

        char sz[32], line2[260];
        ov_format_bytes(f->total_bytes, sz, sizeof(sz));
        if (f->is_sys_nand) {
            snprintf(line2, sizeof(line2), "%.90s  •  %d file%s  •  %s",
                     f->sub_label, f->file_count, f->file_count == 1 ? "" : "s", sz);
        } else {
            snprintf(line2, sizeof(line2), "%d file%s (%s)  •  %.140s",
                     f->file_count, f->file_count == 1 ? "" : "s", sz, f->dir_path);
        }
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.0f, tx, ry + 29, avail_w, C_SEC, line2);

        if (sel) {
            pill(c, bx + bw - 18, ry + 11, action_pill, action_col);
        }
    }
}

static void modal_saves(OvCanvas *c, const V2State *v) {
    touch_modal_begin(true);
    dim(c);
    const OvSaveState *sv = &v->saves;
    int w = 1040, h = 548, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    touch_modal_panel(x, y, w, h);

    ov_draw_text(c, OV_FONT_BOLD, 20.5f, x + 28, y + 16, C_CYAN, "Save Data Manager");
    char sub[240];
    snprintf(sub, sizeof(sub), "%.72s  (%016llX)  •  NAND: user:/project_spider/saves/ (USB-C OpenMTP)",
             sv->title_name, (unsigned long long)sv->app_id);
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.0f, x + 28, y + 44, w - 56, C_SEC, sub);

    // 3-Mode Tab Bar
    int tx = x + 24, ty = y + 70, tw = w - 48, th = 36;
    ov_fill_rrect(c, tx, ty, tw, th, 9.0f, ov_rgba(255, 255, 255, 6));
    ov_stroke_rrect(c, tx, ty, tw, th, 9.0f, 1.0f, C_BORDER);

    char t0[48], t1[48], t2[64];
    snprintf(t0, sizeof(t0), "1: Backup Slots (%d)", sv->slot_count);
    snprintf(t1, sizeof(t1), "2: Game Backups (%d)", sv->backup_count);
    if (sv->everywhere_scanned)
        snprintf(t2, sizeof(t2), "3: Find Everywhere (%d)", sv->found_count);
    else
        snprintf(t2, sizeof(t2), "3: Find Everywhere (SD + NAND + Sys)");

    const char *tabs[3] = { t0, t1, t2 };
    uint32_t tcols[3]   = { C_EMERALD, C_AMBER, C_CYAN };
    int seg = (tw - 8) / 3;
    for (int i = 0; i < 3; i++) {
        int sx = tx + 4 + i * seg;
        bool act = (sv->mode == i);
        ov_touch_add(OV_HIT_SUBTAB, sx, ty, seg - 2, th, i, OV_SUB_SAVES, 0);
        if (act) {
            ov_fill_rrect(c, sx, ty + 3, seg - 2, th - 6, 7.0f, (tcols[i] & 0x00FFFFFF) | 0x26000000);
            ov_stroke_rrect(c, sx, ty + 3, seg - 2, th - 6, 7.0f, 1.2f, tcols[i]);
        }
        ov_draw_text_center(c, OV_FONT_BOLD, 13.0f, sx + (seg - 2) / 2, ty + 10,
                            act ? tcols[i] : C_SEC, tabs[i]);
    }

    int bx = x + 24, by = y + 116, bw = w - 48, bh = 336;
    ov_fill_rrect(c, bx, by, bw, bh, 10.0f, ov_rgba(255, 255, 255, 6));
    ov_stroke_rrect(c, bx, by, bw, bh, 10.0f, 1.0f, C_BORDER);
    ov_touch_add(OV_HIT_SCROLL, bx, by, bw, bh, 58,
                 sv->mode == OV_SAVE_MODE_BACKUP ? OV_LIST_SAVE_SLOTS :
                 (sv->mode == OV_SAVE_MODE_RESTORE ? OV_LIST_SAVE_BACKUPS : OV_LIST_SAVE_FOUND), 0);

    if (sv->mode == OV_SAVE_MODE_BACKUP) {
        ov_draw_text(c, OV_FONT_BOLD, 13.5f, bx + 16, by + 11, C_PRI,
                     "Current Title Live Slots  •  A backs up to NAND: user:/project_spider/saves/");
        if (sv->slot_count > 0) {
            char cnt[32];
            snprintf(cnt, sizeof(cnt), "%d / %d", sv->slot_sel + 1, sv->slot_count);
            ov_draw_text_right(c, OV_FONT_BOLD, 12.5f, bx + bw - 16, by + 12, C_MUTED, cnt);
        }
        if (sv->slot_count == 0) {
            ov_draw_text_center(c, OV_FONT_BOLD, 16.0f, bx + bw / 2, by + 146, C_AMBER,
                                "No Account or Device save slot found for this title yet.");
            ov_draw_text_center(c, OV_FONT_REGULAR, 13.5f, bx + bw / 2, by + 178, C_SEC,
                                "Launch the game once to create a slot, or press R to check Find Everywhere.");
        } else {
            const int vis = 5;
            for (int r = 0; r < vis; r++) {
                int i = sv->slot_scroll + r;
                if (i < 0 || i >= sv->slot_count) break;
                const OvSaveSlot *sl = &sv->slots[i];
                int ry = by + 40 + r * 58;
                bool sel = (i == sv->slot_sel);
                ov_touch_add(OV_HIT_ROW, bx + 10, ry, bw - 20, 52, i, OV_LIST_SAVE_SLOTS, 0);
                if (sel) {
                    ov_fill_rrect(c, bx + 10, ry, bw - 20, 52, 9.0f, ov_rgb(0x23, 0x3A, 0x2B));
                    ov_stroke_rrect(c, bx + 10, ry, bw - 20, 52, 9.0f, 1.3f, C_EMERALD);
                    ov_fill_rrect(c, bx + 14, ry + 8, 4, 36, 2.0f, C_EMERALD);
                } else {
                    ov_fill_rrect(c, bx + 10, ry, bw - 20, 52, 9.0f, ov_rgba(255, 255, 255, 6));
                }
                char line[160];
                snprintf(line, sizeof(line), "%s  (%s)", sl->user_label,
                         sl->save_type == 3 ? "Device Save" : "Account Save");
                ov_draw_text(c, OV_FONT_BOLD, 15.0f, bx + 28, ry + 8, sel ? C_EMERALD : C_PRI, line);
                ov_draw_text(c, OV_FONT_REGULAR, 12.0f, bx + 28, ry + 30, C_SEC,
                             "Destination: user:/project_spider/saves/<TitleID>_<Name>/<timestamp>/");
                if (sel) pill(c, bx + bw - 18, ry + 11, "A: BACKUP -> NAND", C_EMERALD);
            }
        }
    } else if (sv->mode == OV_SAVE_MODE_RESTORE) {
        ov_draw_text(c, OV_FONT_BOLD, 13.5f, bx + 16, by + 11, C_PRI,
                     "Matching Backups (NAND + SD + JKSV + Checkpoint)  •  Auto-backups current save first");
        if (sv->backup_count > 0) {
            char cnt[32];
            snprintf(cnt, sizeof(cnt), "%d / %d", sv->backup_sel + 1, sv->backup_count);
            ov_draw_text_right(c, OV_FONT_BOLD, 12.5f, bx + bw - 16, by + 12, C_MUTED, cnt);
        }
        if (sv->backup_count == 0) {
            ov_draw_text_center(c, OV_FONT_BOLD, 16.0f, bx + bw / 2, by + 146, C_AMBER,
                                "No matching backups found in NAND, SD, JKSV, or Checkpoint.");
            ov_draw_text_center(c, OV_FONT_REGULAR, 13.5f, bx + bw / 2, by + 178, C_SEC,
                                "Press R to search Find Everywhere (other Title IDs, orphans & loose folders).");
        } else {
            draw_save_found_rows(c, sv->backups, sv->backup_count, sv->backup_sel, sv->backup_scroll,
                                 bx, by, bw, "A: RESTORE", C_AMBER, OV_LIST_SAVE_BACKUPS);
        }
    } else {
        ov_draw_text(c, OV_FONT_BOLD, 13.5f, bx + 16, by + 11, C_PRI,
                     "Everywhere: Live System NAND Saves (incl. Orphans) + SD / JKSV / CKPT / NAND");
        if (sv->found_count > 0) {
            char cnt[32];
            snprintf(cnt, sizeof(cnt), "%d / %d", sv->found_sel + 1, sv->found_count);
            ov_draw_text_right(c, OV_FONT_BOLD, 12.5f, bx + bw - 16, by + 12, C_MUTED, cnt);
        }
        if (sv->found_count == 0) {
            ov_draw_text_center(c, OV_FONT_BOLD, 16.0f, bx + bw / 2, by + 146, C_AMBER,
                                "No other saves found on System NAND, SD, or user:/project_spider/.");
            ov_draw_text_center(c, OV_FONT_REGULAR, 13.5f, bx + bw / 2, by + 178, C_SEC,
                                "Press Y to rescan after copying saves over USB-C / OpenMTP.");
        } else {
            draw_save_found_rows(c, sv->found, sv->found_count, sv->found_sel, sv->found_scroll,
                                 bx, by, bw, "A: IMPORT", C_CYAN, OV_LIST_SAVE_FOUND);
        }
    }

    if (sv->last_msg[0]) {
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 13.0f, x + 28, y + 462, w - 56,
                              sv->last_ok ? C_EMERALD : C_ROSE, sv->last_msg);
    }

    int bx_btn = x + 28;
    int by_btn = y + h - 46;
    if (sv->mode == OV_SAVE_MODE_BACKUP) {
        bx_btn = btn(c, bx_btn, by_btn, "A", "Backup -> NAND");
    } else if (sv->mode == OV_SAVE_MODE_RESTORE) {
        bx_btn = btn(c, bx_btn, by_btn, "A", "Restore to Game");
        bx_btn = btn(c, bx_btn + 6, by_btn, "ZR", "Copy -> NAND");
    } else {
        bx_btn = btn(c, bx_btn, by_btn, "A", "Import to Game");
        bx_btn = btn(c, bx_btn + 6, by_btn, "ZR", "Copy -> NAND");
    }
    bx_btn = btn(c, bx_btn + 6, by_btn, "L/R", "Switch View");
    bx_btn = btn(c, bx_btn + 6, by_btn, "Y", "Rescan");
    btn(c, bx_btn + 6, by_btn, "B", "Close");
}

static void modal_cover(OvCanvas *c, const V2State *v) {
    touch_modal_begin(true);
    dim(c);
    const OvCoverState *cv = &v->cover;
    int w = 1080, h = 548, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    touch_modal_panel(x, y, w, h);

    ov_draw_text(c, OV_FONT_BOLD, 20.5f, x + 28, y + 18, C_EMERALD, "Custom Game Cover (HOME Icon)");
    char sub[220];
    snprintf(sub, sizeof(sub), "%.78s  (%016llX)  •  Auto center-crop -> 256x256 JPEG",
             cv->title_name, (unsigned long long)cv->app_id);
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.5f, x + 28, y + 48, w - 56, C_SEC, sub);

    int px = x + w - 28;
    char cnt_lbl[40];
    if (cv->count > 0) snprintf(cnt_lbl, sizeof(cnt_lbl), "%d COVER%s", cv->count, cv->count == 1 ? "" : "S");
    else snprintf(cnt_lbl, sizeof(cnt_lbl), "NO COVERS");
    px -= pill(c, px, y + 16, cnt_lbl, cv->count > 0 ? C_EMERALD : C_AMBER);
    if (cv->has_backup) {
        pill(c, px - 10, y + 16, "BACKUP KEPT", C_CYAN);
    }

    // Two columns: left = scrollable file list, right = live preview panel.
    int bx = x + 24, by = y + 80, bh = 356;
    int pw = 286;
    int rx = x + w - 24 - pw;
    int bw = rx - 16 - bx;
    ov_fill_rrect(c, bx, by, bw, bh, 10.0f, ov_rgba(255, 255, 255, 6));
    ov_stroke_rrect(c, bx, by, bw, bh, 10.0f, 1.0f, C_BORDER);
    ov_touch_add(OV_HIT_SCROLL, bx, by, bw, bh, 50, OV_LIST_COVER, 0);

    if (cv->count == 0) {
        ov_draw_text_center(c, OV_FONT_BOLD, 17.5f, bx + bw / 2, by + 86, C_AMBER,
                            "No cover images (.jpg / .jpeg / .png) found");
        ov_draw_text_center(c, OV_FONT_REGULAR, 14.0f, bx + bw / 2, by + 130, C_PRI,
                            "Drop images over USB-C (OpenMTP) into:");
        ov_draw_text_center(c, OV_FONT_BOLD, 15.0f, bx + bw / 2, by + 160, C_CYAN,
                            "user:/project_spider/covers/");
        ov_draw_text_center(c, OV_FONT_REGULAR, 13.5f, bx + bw / 2, by + 198, C_SEC,
                            "Or on microSD: sdmc:/switch/ouncevault/covers/");
        ov_draw_text_center(c, OV_FONT_REGULAR, 13.0f, bx + bw / 2, by + 238, C_MUTED,
                            "Any JPG/PNG is automatically center-cropped");
        ov_draw_text_center(c, OV_FONT_REGULAR, 13.0f, bx + bw / 2, by + 258, C_MUTED,
                            "& resized to 256x256 baseline JPEG.");
    } else {
        ov_draw_text(c, OV_FONT_BOLD, 13.5f, bx + 16, by + 12, C_PRI, "Select cover image");
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.0f, bx + 150, by + 14, bw - 166, C_MUTED,
                              "user:/project_spider/covers/  &  sdmc:/switch/ouncevault/covers/");
        int visible = 6;
        int start = cv->scroll;
        if (start < 0) start = 0;
        int end = start + visible;
        if (end > cv->count) end = cv->count;
        for (int i = start; i < end; i++) {
            const OvCoverFile *cf = &cv->items[i];
            int row = i - start;
            int ry = by + 42 + row * 50;
            bool sel = (i == cv->sel);
            ov_touch_add(OV_HIT_ROW, bx + 10, ry, bw - 20, 44, i, OV_LIST_COVER, 0);
            if (sel) {
                ov_fill_rrect(c, bx + 10, ry, bw - 20, 44, 8.0f, ov_rgb(0x23, 0x3A, 0x2B));
                ov_stroke_rrect(c, bx + 10, ry, bw - 20, 44, 8.0f, 1.2f, (C_EMERALD & 0x00FFFFFF) | 0x88000000);
            }

            uint32_t sc = cf->from_sd ? C_AMBER : C_CYAN;
            ov_fill_rrect(c, bx + 18, ry + 10, 54, 24, 6.0f, (sc & 0x00FFFFFF) | 0x24000000);
            ov_stroke_rrect(c, bx + 18, ry + 10, 54, 24, 6.0f, 1.0f, (sc & 0x00FFFFFF) | 0x99000000);
            ov_draw_text_center(c, OV_FONT_BOLD, 11.5f, bx + 45, ry + 16, sc, cf->from_sd ? "SD" : "MTP");

            ov_draw_text_ellipsis(c, OV_FONT_BOLD, 14.5f, bx + 84, ry + 13, bw - 250,
                                  sel ? C_EMERALD : C_PRI, cf->name);

            char sz[32];
            ov_format_bytes(cf->size, sz, sizeof(sz));
            if (sel) {
                pill(c, bx + bw - 20, ry + 7, "A: APPLY", C_EMERALD);
                ov_draw_text_right(c, OV_FONT_REGULAR, 12.5f, bx + bw - 122, ry + 15, C_SEC, sz);
            } else {
                ov_draw_text_right(c, OV_FONT_REGULAR, 12.5f, bx + bw - 22, ry + 15, C_SEC, sz);
            }
        }
        if (cv->count > visible) {
            char pos[32];
            snprintf(pos, sizeof(pos), "%d / %d", cv->sel + 1, cv->count);
            ov_draw_text_right(c, OV_FONT_REGULAR, 12.0f, bx + bw - 16, by + bh - 20, C_MUTED, pos);
        }
    }

    // ---- Right column: live preview ----
    ov_fill_rrect(c, rx, by, pw, bh, 10.0f, ov_rgba(255, 255, 255, 6));
    ov_stroke_rrect(c, rx, by, pw, bh, 10.0f, 1.0f, C_BORDER);
    ov_draw_text_center(c, OV_FONT_BOLD, 12.5f, rx + pw / 2, by + 12, C_SEC, "LIVE PREVIEW");

    const int pd = OV_COVER_PREVIEW_DIM;
    int ix = rx + (pw - pd) / 2;
    int iy = by + 36;
    bool have_sel = cv->count > 0 && cv->sel >= 0 && cv->sel < cv->count;
    bool show_img = have_sel && cv->preview_ok && cv->preview_rgba &&
                    cv->preview_idx == cv->sel && cv->preview_w > 0 && cv->preview_h > 0;

    // Subtle frame behind the image, themed via the palette remap.
    ov_fill_rrect(c, ix - 5, iy - 5, pd + 10, pd + 10, 16.0f, ov_rgb(0x17, 0x22, 0x19));
    if (show_img) {
        ov_blit_rgba_rrect(c, ix, iy, pd, pd, 12.0f, cv->preview_rgba, cv->preview_w, cv->preview_h);
        ov_stroke_rrect(c, ix - 3, iy - 3, pd + 6, pd + 6, 14.0f, 2.0f, (C_EMERALD & 0x00FFFFFF) | 0xCC000000);
    } else {
        ov_fill_rrect(c, ix, iy, pd, pd, 12.0f, ov_rgb(0x1C, 0x28, 0x1D));
        ov_stroke_rrect(c, ix - 3, iy - 3, pd + 6, pd + 6, 14.0f, 1.5f,
                        ((have_sel ? C_ROSE : C_BORDER) & 0x00FFFFFF) | 0xAA000000);
        if (have_sel) {
            ov_draw_text_center(c, OV_FONT_BOLD, 14.5f, ix + pd / 2, iy + pd / 2 - 22, C_ROSE,
                                "Preview unavailable");
            if (cv->preview_err[0]) {
                ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 11.5f, ix + 10, iy + pd / 2 + 6, pd - 20,
                                      C_MUTED, cv->preview_err);
            }
        } else {
            ov_draw_text_center(c, OV_FONT_REGULAR, 13.5f, ix + pd / 2, iy + pd / 2 - 8, C_MUTED,
                                "No cover selected");
        }
    }

    int my = iy + pd + 14;
    if (have_sel) {
        const OvCoverFile *cf = &cv->items[cv->sel];
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 14.0f, rx + 14, my, pw - 28, C_PRI, cf->name);

        char dims[48];
        if (cv->src_w > 0 && cv->src_h > 0)
            snprintf(dims, sizeof(dims), "%d x %d", cv->src_w, cv->src_h);
        else
            snprintf(dims, sizeof(dims), "unknown");
        char sz[32];
        ov_format_bytes(cf->size, sz, sizeof(sz));

        int ly = my + 26;
        ov_draw_text(c, OV_FONT_REGULAR, 12.5f, rx + 16, ly, C_MUTED, "Source");
        ov_draw_text_right(c, OV_FONT_BOLD, 12.5f, rx + pw - 16, ly, C_SEC, dims);
        ly += 21;
        ov_draw_text(c, OV_FONT_REGULAR, 12.5f, rx + 16, ly, C_MUTED, "File size");
        ov_draw_text_right(c, OV_FONT_BOLD, 12.5f, rx + pw - 16, ly, C_SEC, sz);
        ly += 21;
        ov_draw_text(c, OV_FONT_REGULAR, 12.5f, rx + 16, ly, C_MUTED, "Storage");
        uint32_t sc = cf->from_sd ? C_AMBER : C_CYAN;
        ov_draw_text_right(c, OV_FONT_BOLD, 12.5f, rx + pw - 16, ly, sc, cf->from_sd ? "SD" : "USER");
        ly += 24;
        ov_draw_text_center(c, OV_FONT_REGULAR, 11.5f, rx + pw / 2, ly, C_MUTED,
                            show_img ? "Exact crop shown on HOME (256x256)" : " ");
    } else {
        ov_draw_text_center(c, OV_FONT_REGULAR, 12.5f, rx + pw / 2, my + 8, C_MUTED,
                            "Pick an image to preview it here");
    }

    if (cv->last_msg[0]) {
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 13.5f, x + 28, y + h - 76, w - 56,
                              cv->last_ok ? C_EMERALD : C_ROSE, cv->last_msg);
    } else if (!v->nup.keys_present) {
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 13.5f, x + 28, y + h - 76, w - 56, C_ROSE,
                              "Missing sdmc:/switch/prod.keys — required to rebuild Control NCA.");
    }

    int bx_btn = x + 28, by_btn = y + h - 48;
    if (cv->count > 0 && v->nup.keys_present) {
        bx_btn = btn(c, bx_btn, by_btn, "A", "Apply Cover");
        bx_btn += 12;
    }
    if (cv->has_backup && v->nup.keys_present) {
        bx_btn = btn(c, bx_btn, by_btn, "X", "Restore Original");
        bx_btn += 12;
    }
    bx_btn = btn(c, bx_btn, by_btn, "Y", "Rescan");
    btn(c, bx_btn + 12, by_btn, "B", "Close");
}

static void modal_confirm_kaihen_crit(OvCanvas *c, const V2State *v) {
    touch_modal_begin(true);
    dim(c);
    int w = 780, h = 230, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    touch_modal_panel(x, y, w, h);
    ov_draw_text(c, OV_FONT_BOLD, 20.0f, x + 28, y + 22, C_ROSE, "Warning: Disabling seedswap-sig Plugin");
    ov_draw_text(c, OV_FONT_REGULAR, 14.5f, x + 28, y + 66, C_PRI,
                 "seedswap-sig is required to launch HOME-installed .nup games and forwarders.");
    ov_draw_text(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 96, C_AMBER,
                 "If you disable its auto-start, installed games will fail to boot after relaunching kaiHEN.");
    int bx = btn(c, x + 28, y + h - 48, "A", "Disable Anyway");
    btn(c, bx + 14, y + h - 48, "B", "Cancel");
}


// ---------------- Per-game Extras Finder modal ----------------
static uint32_t extras_kind_color(OvExtraKind k) {
    switch (k) {
    case OV_EXTRA_UPDATE: return C_CYAN;
    case OV_EXTRA_DLC:    return C_PURPLE;
    case OV_EXTRA_MOD:    return C_EMERALD;
    case OV_EXTRA_SAVE:   return C_AMBER;
    case OV_EXTRA_COVER:  return C_ROSE;
    default:              return C_SEC;
    }
}

static int extras_vis_count_ui(const V2State *v) {
    if (v->extras_filter <= 0) return v->extras.count;
    int k = v->extras_filter - 1;
    return (k < OV_EXTRA_KIND_COUNT) ? v->extras.counts[k] : 0;
}

static int extras_item_for_vis(const V2State *v, int vis) {
    if (vis < 0) return -1;
    int n = 0;
    for (int i = 0; i < v->extras.count; i++) {
        if (v->extras_filter > 0 && (int)v->extras.items[i].kind != v->extras_filter - 1) continue;
        if (n == vis) return i;
        n++;
    }
    return -1;
}

static const char *extras_action_label(const OvExtraItem *it) {
    switch (it->kind) {
    case OV_EXTRA_UPDATE: return "[A] Install Update";
    case OV_EXTRA_DLC:    return "[A] Install DLC";
    case OV_EXTRA_MOD:    return it->can_toggle ? (it->disabled ? "[A] Enable Mod" : "[A] Disable Mod") : "[A] Show Info";
    case OV_EXTRA_SAVE:   return "[A] Save Manager";
    case OV_EXTRA_COVER:  return "[A] Cover Picker";
    default:              return "[A]";
    }
}

static void modal_extras(OvCanvas *c, const V2State *v) {
    touch_modal_begin(true);
    dim(c);
    int w = 1120, h = 612, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    touch_modal_panel(x, y, w, h);

    const OvExtrasResult *ex = &v->extras;
    ov_draw_text(c, OV_FONT_BOLD, 21.0f, x + 28, y + 16, C_CYAN, "Extras Finder");
    char sub[220];
    snprintf(sub, sizeof(sub), "%s", ex->name[0] ? ex->name : "HOME title");
    int exw = ov_text_width(OV_FONT_BOLD, 21.0f, "Extras Finder");
    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 17.0f, x + 28 + exw + 18, y + 19, 520, C_PRI, sub);
    char tid[96];
    snprintf(tid, sizeof(tid), "Base TID %016llX   offline: SD + NAND", (unsigned long long)ex->base_tid);
    ov_draw_text_right(c, OV_FONT_REGULAR, 13.0f, x + w - 28, y + 22, C_SEC, tid);
    ov_fill_rect(c, x + 28, y + 52, w - 56, 1, C_BORDER);

    // Category chips (touch = filter)
    static const char *const chip_names[6] = { "All", "Updates", "DLC", "Mods", "Saves", "Covers" };
    int cx = x + 28, cy = y + 62;
    for (int k = 0; k < 6; k++) {
        int cnt = (k == 0) ? ex->count : ex->counts[k - 1];
        char lbl[40];
        snprintf(lbl, sizeof(lbl), "%s (%d)", chip_names[k], cnt);
        int cw = ov_text_width(OV_FONT_BOLD, 13.5f, lbl) + 30;
        bool act = (v->extras_filter == k);
        uint32_t col = (k == 0) ? C_PRI : extras_kind_color((OvExtraKind)(k - 1));
        ov_fill_rrect(c, cx, cy, cw, 32, 9.0f, act ? ((col & 0x00FFFFFF) | 0x38000000) : ov_rgb(0x17, 0x22, 0x19));
        ov_stroke_rrect(c, cx, cy, cw, 32, 9.0f, act ? 1.5f : 1.0f, act ? col : C_BORDER);
        ov_draw_text_center(c, OV_FONT_BOLD, 13.5f, cx + cw / 2, cy + 8, act ? C_PRI : C_SEC, lbl);
        ov_touch_add(OV_HIT_SUBTAB, cx, cy, cw, 32, k, OV_SUB_EXTRAS, 0);
        cx += cw + 10;
    }
    ov_draw_text_right(c, OV_FONT_REGULAR, 12.5f, x + w - 28, cy + 9, C_MUTED, "< / >  filter");

    // List
    int lx = x + 20, ly = y + 106, lw = w - 40, lh = 6 * 66 + 8;
    ov_touch_add(OV_HIT_SCROLL, lx, ly, lw, lh, 66, OV_LIST_EXTRAS, 0);
    int vis_n = extras_vis_count_ui(v);
    if (vis_n == 0) {
        ov_draw_text_center(c, OV_FONT_BOLD, 18.0f, x + w / 2, ly + 150, C_PRI,
                            v->extras_filter == 0 ? "Nothing found locally for this game"
                                                  : "Nothing in this category");
        ov_draw_text_center(c, OV_FONT_REGULAR, 14.0f, x + w / 2, ly + 186, C_SEC,
                            "Looked on sdmc:/ and user:/project_spider/ for updates, DLC, mods, saves and covers.");
        ov_draw_text_center(c, OV_FONT_REGULAR, 14.0f, x + w / 2, ly + 212, C_MUTED,
                            "Files are matched by the game's TitleID (or its name for saves and covers).");
    }
    for (int r = 0; r < 6; r++) {
        int vis = v->extras_scroll + r;
        if (vis >= vis_n) break;
        int ii = extras_item_for_vis(v, vis);
        if (ii < 0) break;
        const OvExtraItem *it = &ex->items[ii];
        int ry = ly + 4 + r * 66;
        bool sel = (vis == v->extras_sel);
        uint32_t kc = extras_kind_color(it->kind);
        ov_touch_add(OV_HIT_ROW, lx + 8, ry, lw - 16, 60, vis, OV_LIST_EXTRAS, 0);
        if (sel) {
            ov_fill_rrect(c, lx + 8, ry, lw - 16, 60, 10.0f, ov_rgb(0x2C, 0x40, 0x2E));
            ov_stroke_rrect(c, lx + 8, ry, lw - 16, 60, 10.0f, 1.4f, (kc & 0x00FFFFFF) | 0xCC000000);
            ov_fill_rrect(c, lx + 12, ry + 10, 4, 40, 2.0f, kc);
        } else {
            ov_fill_rrect(c, lx + 8, ry, lw - 16, 60, 10.0f, ov_rgba(255, 255, 255, 6));
        }
        ov_fill_rrect(c, lx + 26, ry + 15, 84, 30, 7.0f, (kc & 0x00FFFFFF) | 0x24000000);
        ov_stroke_rrect(c, lx + 26, ry + 15, 84, 30, 7.0f, 1.0f, (kc & 0x00FFFFFF) | 0xAA000000);
        ov_draw_text_center(c, OV_FONT_BOLD, 12.0f, lx + 68, ry + 22, kc, ov_extras_kind_label(it->kind));

        char sz[40];
        ov_format_bytes(it->size, sz, sizeof(sz));
        char right[96];
        snprintf(right, sizeof(right), "%s%s", it->size_partial ? ">" : "", sz);
        int rw = ov_text_width(OV_FONT_BOLD, 13.0f, right);
        int note_w = it->note[0] ? ov_text_width(OV_FONT_BOLD, 12.5f, it->note) + 18 : 0;
        int right_edge = lx + lw - 26;
        ov_draw_text_right(c, OV_FONT_BOLD, 13.0f, right_edge, ry + 9, C_SEC, right);
        if (it->note[0]) {
            uint32_t nc = (it->kind == OV_EXTRA_MOD && it->is_dir) ? (it->disabled ? C_AMBER : C_EMERALD) : C_SEC;
            ov_draw_text_right(c, OV_FONT_BOLD, 12.5f, right_edge, ry + 33, nc, it->note);
        }
        int reserve = (rw > note_w ? rw : note_w) + 30;
        int tx = lx + 124;
        int avail = (lx + lw - 26 - reserve) - tx;
        if (avail < 200) avail = 200;
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 15.0f, tx, ry + 8, avail, C_PRI, it->name);
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.0f, tx, ry + 33, avail, C_SEC, it->path);
    }

    // Status line + buttons
    int sy = y + h - 84;
    char st[200];
    int sel_ii = extras_item_for_vis(v, v->extras_sel);
    if (sel_ii >= 0) {
        snprintf(st, sizeof(st), "%d item%s%s   •   selected: %s", vis_n, vis_n == 1 ? "" : "s",
                 ex->truncated ? " (list capped at 64)" : "", extras_action_label(&ex->items[sel_ii]));
    } else {
        snprintf(st, sizeof(st), "0 items%s", ex->truncated ? " (list capped at 64)" : "");
    }
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.0f, x + 28, sy, w - 56, C_MUTED, st);

    int bx = x + 28, by = y + h - 48;
    if (sel_ii >= 0) {
        bx = btn(c, bx, by, "A", extras_action_label(&ex->items[sel_ii]) + 4);
        bx += 10;
        bx = btn(c, bx, by, "X", "Full Path");
        bx += 10;
    }
    bx = btn(c, bx, by, "Y", "Rescan");
    bx += 10;
    btn(c, bx, by, "B", "Close");

    // Full path / info page
    if (v->extras_info && sel_ii >= 0) {
        const OvExtraItem *it = &ex->items[sel_ii];
        int iw = 980, ih = 300, ix = (OV_SCREEN_W - iw) / 2, iy = (OV_SCREEN_H - ih) / 2;
        ov_fill_rect(c, 0, 0, OV_SCREEN_W, OV_SCREEN_H, ov_rgba(0x0C, 0x14, 0x0E, 150));
        card(c, ix, iy, iw, ih);
        touch_modal_panel(ix, iy, iw, ih);
        char t[64];
        snprintf(t, sizeof(t), "%s details", ov_extras_kind_label(it->kind));
        ov_draw_text(c, OV_FONT_BOLD, 20.0f, ix + 28, iy + 20, extras_kind_color(it->kind), t);
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 16.0f, ix + 28, iy + 62, iw - 56, C_PRI, it->name);
        ov_draw_text(c, OV_FONT_REGULAR, 13.0f, ix + 28, iy + 100, C_MUTED, "Full path");
        // Wrap long paths onto two lines.
        char l1[120], l2[400];
        snprintf(l1, sizeof(l1), "%.100s", it->path);
        snprintf(l2, sizeof(l2), "%s", strlen(it->path) > 100 ? it->path + 100 : "");
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, ix + 28, iy + 122, iw - 56, C_SEC, l1);
        if (l2[0]) ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, ix + 28, iy + 144, iw - 56, C_SEC, l2);
        char sz[40], info[200];
        ov_format_bytes(it->size, sz, sizeof(sz));
        snprintf(info, sizeof(info), "Size: %s%s    Type: %s    Status: %s", it->size_partial ? ">" : "", sz,
                 it->is_dir ? "folder" : "file", it->note[0] ? it->note : "-");
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, ix + 28, iy + 180, iw - 56, C_SEC, info);
        if (it->tid) {
            snprintf(info, sizeof(info), "TitleID in name: %016llX", (unsigned long long)it->tid);
            ov_draw_text(c, OV_FONT_REGULAR, 14.0f, ix + 28, iy + 204, C_SEC, info);
        }
        btn(c, ix + 28, iy + ih - 46, "B", "Back");
    }
}

void ov_v2_render(uint32_t *fb_pixels, int stride_px, const V2State *v) {
    ov_touch_begin_frame();
    OvCanvas canvas = { .pixels = fb_pixels, .width = OV_SCREEN_W, .height = OV_SCREEN_H, .stride_px = stride_px };
    OvCanvas *c = &canvas;
    ov_draw_damask_bg(c);
    ov_draw_glow(c, 220.0f, 40.0f, 460.0f, 180.0f, ov_rgb(0x6E, 0x8F, 0x63), 0.06f);
    ov_draw_glow(c, 1080.0f, 60.0f, 380.0f, 160.0f, ov_rgb(0xC8, 0xB5, 0x7A), 0.04f);
    g_bg_banner_on = usb_bg_banner_active(v);
    header(c, v);
    draw_usb_bg_banner(c, v);
    switch (v->tab) {
    case V2_TAB_USB: draw_usb(c, v); break;
    case V2_TAB_NUP: draw_nup(c, v); break;
    case V2_TAB_LAUNCHER: draw_launcher(c, v); break;
    case V2_TAB_FORWARDERS: draw_forwarders(c, v); break;
    case V2_TAB_KAIHEN: draw_kaihen(c, v); break;
    case V2_TAB_FILES: draw_files(c, v); break;
    case V2_TAB_THEMES: draw_themes(c, v); break;
    case V2_TAB_LOG: draw_log(c, v); break;
    default: break;
    }
    footer(c, v);

    switch (v->modal) {
    case V2_MODAL_PROGRESS: modal_progress(c, v); break;
    case V2_MODAL_CONFIRM_DELETE: modal_confirm(c, v, false); break;
    case V2_MODAL_CONFIRM_USER_ROOT: modal_user_root_warn(c, v, false); break;
    case V2_MODAL_CONFIRM_USER_ROOT_USB: modal_user_root_warn(c, v, true); break;
    case V2_MODAL_CONFIRM_LAUNCH: modal_confirm(c, v, true); break;
    case V2_MODAL_CONFIRM_NUP_INSTALL: modal_confirm_nup(c, v); break;
    case V2_MODAL_POST_NUP_INSTALL: modal_post_nup(c, v); break;
    case V2_MODAL_CONFIRM_HOME_REMOVE: modal_confirm_home_remove(c, v); break;
    case V2_MODAL_BLACKLIST: modal_blacklist(c, v); break;
    case V2_MODAL_CONFIRM_FWD_INSTALL: modal_confirm_fwd(c, v); break;
    case V2_MODAL_SAVES: modal_saves(c, v); break;
    case V2_MODAL_COVER: modal_cover(c, v); break;
    case V2_MODAL_CONFIRM_KAIHEN_CRIT: modal_confirm_kaihen_crit(c, v); break;
    case V2_MODAL_INFO: modal_info(c, v); break;
    case V2_MODAL_MOD_CONFIRM: modal_mod_confirm(c, v); break;
    case V2_MODAL_MOD_PICK: modal_mod_pick(c, v); break;
    case V2_MODAL_MOD_POST: modal_mod_post(c, v); break;
    case V2_MODAL_CONFIRM_MOD_UNINSTALL: modal_confirm_mod_uninstall(c, v); break;
    case V2_MODAL_EXTRAS: modal_extras(c, v); break;
    default: break;
    }

    if (v->arcade_open) {
        ov_arcade_render(c, &v->arcade, &v->arcade_prog);
    }
    if (!v->arcade_open && v->toast.frames_left > 0 && v->toast.text[0]) {
        int tw = ov_text_width(OV_FONT_BOLD, 14.5f, v->toast.text) + 42;
        if (tw > 1100) tw = 1100;
        int tx = (OV_SCREEN_W - tw) / 2;
        int ty = (ov_layout_get() == OV_LAYOUT_DOCK) ? 556 : 612;
        ov_fill_rrect(c, tx, ty, tw, 38, 19.0f, ov_rgb(0x17, 0x22, 0x19));
        ov_stroke_rrect(c, tx, ty, tw, 38, 19.0f, 1.5f, v->toast.accent_color);
        ov_draw_text_center(c, OV_FONT_BOLD, 14.5f, OV_SCREEN_W / 2, ty + 10, C_PRI, v->toast.text);
    }
    ov_touch_end_frame();
}
