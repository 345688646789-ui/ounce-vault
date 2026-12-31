#include "ov_ui.h"
#include "ov_gfx.h"
#include "ov_safety.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

const char * const OV_FOLDER_PRESETS[] = {
    "sm_ps4",
    "sm_sd",
    "tasm",
    "games",
    "backup",
    "new_folder",
};
const int OV_FOLDER_PRESET_COUNT = 6;

// Palette — Sleek Switch 2 Dark Glass
static const uint32_t __attribute__((unused)) COL_BG_TOP       = 0xFF192217u; // #0B0F19
static const uint32_t __attribute__((unused)) COL_BG_BOT       = 0xFF202C1Eu; // #0D1422
static const uint32_t COL_CARD         = 0xFF202C1Eu; // #141B2D
static const uint32_t COL_CARD_DARK    = 0xFF192217u; // #101622
static const uint32_t COL_CARD_BORDER  = 0xFF3F523Du; // #1E293B
static const uint32_t COL_ROW_SEL      = 0xFF2E402Eu; // #162B45
static const uint32_t COL_ROW_HOVER_BD = 0x99F8BD38u; // #38BDF8 @ 60%

static const uint32_t COL_CYAN         = 0xFF9BA86Fu; // #38BDF8
static const uint32_t COL_BLUE         = 0xFF76A885u; // #3B82F6
static const uint32_t COL_EMERALD      = 0xFF83C27Au; // #10B981
static const uint32_t COL_AMBER        = 0xFF5AB4D9u; // #F59E0B
static const uint32_t COL_ROSE         = 0xFF6B6BD9u; // #F43F5E
static const uint32_t COL_PURPLE       = 0xFF7AB5C8u; // #A78BFA

static const uint32_t COL_TEXT_PRI     = 0xFFE8F3F1u; // #F1F5F9
static const uint32_t COL_TEXT_SEC     = 0xFFB0C6B7u; // #94A3B8
static const uint32_t COL_TEXT_MUTED   = 0xFF7A917Eu; // #64748B

void ov_format_bytes(uint64_t bytes, char *out, size_t out_sz) {
    const double KB = 1024.0;
    const double MB = 1024.0 * 1024.0;
    const double GB = 1024.0 * 1024.0 * 1024.0;
    if (bytes >= (uint64_t)GB) {
        snprintf(out, out_sz, "%.2f GB", (double)bytes / GB);
    } else if (bytes >= (uint64_t)MB) {
        snprintf(out, out_sz, "%.1f MB", (double)bytes / MB);
    } else if (bytes >= (uint64_t)KB) {
        snprintf(out, out_sz, "%.1f KB", (double)bytes / KB);
    } else {
        snprintf(out, out_sz, "%llu B", (unsigned long long)bytes);
    }
}

static bool ends_with_ci(const char *s, const char *ext) {
    size_t sl = strlen(s), el = strlen(ext);
    if (sl < el) return false;
    const char *p = s + (sl - el);
    for (size_t i = 0; i < el; ++i) {
        char a = p[i], b = ext[i];
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b) return false;
    }
    return true;
}

static void draw_pill(OvCanvas *c, int x, int y, int h, uint32_t bg, uint32_t border, uint32_t fg, const char *label, bool with_lock) {
    int tw = ov_text_width(OV_FONT_BOLD, 13.0f, label);
    int icon_w = with_lock ? 16 : 0;
    int w = tw + icon_w + 22;
    ov_fill_rrect(c, x, y, w, h, h * 0.5f, bg);
    ov_stroke_rrect(c, x, y, w, h, h * 0.5f, 1.2f, border);
    int tx = x + 11;
    if (with_lock) {
        ov_icon_lock(c, tx, y + (h - 13) / 2, 13, fg);
        tx += 17;
    }
    ov_draw_text(c, OV_FONT_BOLD, 13.0f, tx, y + (h - 13) / 2 - 1, fg, label);
}

static int draw_btn_hint(OvCanvas *c, int x, int y, const char *btn, const char *label, bool enabled) {
    uint32_t bg     = enabled ? ov_rgb(0x26, 0x37, 0x28) : ov_rgb(0x17, 0x22, 0x19);
    uint32_t border = enabled ? ov_rgb(0x54, 0x6A, 0x4D) : ov_rgb(0x3D, 0x52, 0x3F);
    uint32_t btxt   = enabled ? COL_TEXT_PRI : ov_rgb(0x54, 0x6A, 0x4D);
    uint32_t ltxt   = enabled ? COL_TEXT_SEC : ov_rgb(0x5E, 0x73, 0x60);

    int bw = ov_text_width(OV_FONT_BOLD, 13.0f, btn) + 14;
    if (bw < 24) bw = 24;
    ov_fill_rrect(c, x, y, bw, 24, 6.0f, bg);
    ov_stroke_rrect(c, x, y, bw, 24, 6.0f, 1.0f, border);
    ov_draw_text_center(c, OV_FONT_BOLD, 13.0f, x + bw / 2, y + 5, btxt, btn);

    int lw = ov_text_width(OV_FONT_REGULAR, 14.0f, label);
    ov_draw_text(c, OV_FONT_REGULAR, 14.0f, x + bw + 7, y + 4, ltxt, label);
    return x + bw + 7 + lw + 18;
}

static void draw_capacity_card(OvCanvas *c, int x, int y, int w, int h,
                               const char *title, const char *subtitle,
                               bool is_user, bool active, const StorageInfo *info) {
    uint32_t bg = active ? ov_rgb(0x2C, 0x40, 0x2E) : COL_CARD;
    uint32_t bd = active ? ov_rgba(0xC8, 0xB5, 0x7A, 190) : COL_CARD_BORDER;
    ov_fill_rrect(c, x, y, w, h, 14.0f, bg);
    ov_stroke_rrect(c, x, y, w, h, 14.0f, active ? 1.6f : 1.0f, bd);

    // Icon badge
    uint32_t ic_bg = is_user ? ov_rgba(0x6F, 0xA8, 0x9B, 40) : ov_rgba(0xC8, 0xB5, 0x7A, 36);
    uint32_t ic_col = is_user ? COL_CYAN : COL_PURPLE;
    ov_fill_rrect(c, x + 16, y + 15, 36, 36, 10.0f, ic_bg);
    if (is_user) ov_icon_chip(c, x + 23, y + 22, 22, ic_col);
    else         ov_icon_sd(c, x + 23, y + 22, 22, ic_col);

    ov_draw_text(c, OV_FONT_BOLD, 16.0f, x + 62, y + 14, COL_TEXT_PRI, title);
    ov_draw_text(c, OV_FONT_REGULAR, 12.5f, x + 62, y + 34, COL_TEXT_MUTED, subtitle);

    if (!info->mounted) {
        char err[64];
        snprintf(err, sizeof(err), "Mount failed: 0x%08X", info->mount_error);
        ov_draw_text_right(c, OV_FONT_BOLD, 14.0f, x + w - 18, y + 22, COL_ROSE, err);
        ov_fill_rrect(c, x + 16, y + h - 18, w - 32, 8, 4.0f, ov_rgba(0xD9, 0x6B, 0x6B, 40));
        return;
    }

    uint64_t used = (info->total_bytes > info->free_bytes) ? (info->total_bytes - info->free_bytes) : 0;
    double ratio = (info->total_bytes > 0) ? ((double)used / (double)info->total_bytes) : 0.0;
    if (ratio < 0.0) ratio = 0.0;
    if (ratio > 1.0) ratio = 1.0;

    char free_s[32], total_s[32], stat_s[96];
    ov_format_bytes(info->free_bytes, free_s, sizeof(free_s));
    ov_format_bytes(info->total_bytes, total_s, sizeof(total_s));
    snprintf(stat_s, sizeof(stat_s), "%s free", free_s);
    ov_draw_text_right(c, OV_FONT_BOLD, 16.0f, x + w - 18, y + 13, COL_TEXT_PRI, stat_s);

    char sub_stat[64];
    snprintf(sub_stat, sizeof(sub_stat), "%.0f%% used of %s", ratio * 100.0, total_s);
    ov_draw_text_right(c, OV_FONT_REGULAR, 12.5f, x + w - 18, y + 33, COL_TEXT_SEC, sub_stat);

    // Capacity progress bar
    int bar_x = x + 16;
    int bar_y = y + h - 19;
    int bar_w = w - 32;
    int bar_h = 8;
    ov_fill_rrect(c, bar_x, bar_y, bar_w, bar_h, 4.0f, ov_rgb(0x12, 0x1C, 0x15));

    int fill_w = (int)(bar_w * ratio);
    if (fill_w < 8 && ratio > 0.001) fill_w = 8;
    if (fill_w > 0) {
        uint32_t c_left  = ratio > 0.92 ? COL_ROSE : (ratio > 0.80 ? COL_AMBER : (is_user ? COL_CYAN : COL_PURPLE));
        uint32_t c_right = ratio > 0.92 ? ov_rgb(0xD9, 0x6B, 0x6B) : (ratio > 0.80 ? ov_rgb(0xD9, 0xB4, 0x5A) : COL_BLUE);
        ov_fill_rrect_hgrad(c, bar_x, bar_y, fill_w, bar_h, 4.0f, c_left, c_right);
    }
}

static void draw_header(OvCanvas *c, const AppState *st) {
    // Brand left
    ov_icon_vault(c, 28, 16, 40, COL_CYAN, COL_EMERALD);
    #ifdef OV_SWITCH1
    ov_draw_text(c, OV_FONT_BOLD, 23.0f, 80, 15, COL_TEXT_PRI, "OunceVault NX");
#else
    ov_draw_text(c, OV_FONT_BOLD, 23.0f, 80, 15, COL_TEXT_PRI, "OunceVault");
#endif
    ov_draw_text(c, OV_FONT_REGULAR, 12.5f, 81, 41, COL_TEXT_MUTED, "Switch 2 Safe Storage & OpenMTP Manager");

    // Center-right segmented tabs
    int seg_x = 466;
    int seg_y = 16;
    int seg_w = 376;
    int seg_h = 40;
    ov_fill_rrect(c, seg_x, seg_y, seg_w, seg_h, 12.0f, COL_CARD);
    ov_stroke_rrect(c, seg_x, seg_y, seg_w, seg_h, 12.0f, 1.0f, COL_CARD_BORDER);

    int tab_w = (seg_w - 8) / 2;
    // Tab 0: USER (NAND)
    bool u_act = (st->active_tab == TAB_USER);
    if (u_act) {
        ov_fill_rrect(c, seg_x + 4, seg_y + 4, tab_w, seg_h - 8, 9.0f, ov_rgba(0x6E, 0x8F, 0x63, 60));
        ov_stroke_rrect(c, seg_x + 4, seg_y + 4, tab_w, seg_h - 8, 9.0f, 1.2f, ov_rgba(0xC8, 0xB5, 0x7A, 180));
    }
    ov_fill_rrect(c, seg_x + 14, seg_y + 11, 22, 18, 5.0f, ov_rgb(0x26, 0x37, 0x28));
    ov_draw_text_center(c, OV_FONT_BOLD, 12.0f, seg_x + 25, seg_y + 13, u_act ? COL_CYAN : COL_TEXT_MUTED, "L");
    ov_draw_text(c, OV_FONT_BOLD, 14.5f, seg_x + 44, seg_y + 12, u_act ? COL_TEXT_PRI : COL_TEXT_SEC, "USER (NAND)");

    // Tab 1: SD CARD
    bool s_act = (st->active_tab == TAB_SD);
    int tx2 = seg_x + 4 + tab_w;
    if (s_act) {
        ov_fill_rrect(c, tx2, seg_y + 4, tab_w, seg_h - 8, 9.0f, ov_rgba(0xC8, 0xB5, 0x7A, 46));
        ov_stroke_rrect(c, tx2, seg_y + 4, tab_w, seg_h - 8, 9.0f, 1.2f, ov_rgba(0xC8, 0xB5, 0x7A, 170));
    }
    ov_fill_rrect(c, tx2 + 16, seg_y + 11, 22, 18, 5.0f, ov_rgb(0x26, 0x37, 0x28));
    ov_draw_text_center(c, OV_FONT_BOLD, 12.0f, tx2 + 27, seg_y + 13, s_act ? COL_PURPLE : COL_TEXT_MUTED, "R");
    ov_draw_text(c, OV_FONT_BOLD, 14.5f, tx2 + 46, seg_y + 12, s_act ? COL_TEXT_PRI : COL_TEXT_SEC, "SD CARD");

    // Right status pill
    const char *cur = st->cur_path[st->active_tab];
    if (st->active_tab == TAB_USER) {
        if (ov_is_user_safe_zone_dir(cur)) {
            const char *lbl = "SAFE ZONE  •  WRITABLE";
            int pw = ov_text_width(OV_FONT_BOLD, 13.0f, lbl) + 22;
            draw_pill(c, 1252 - pw, 21, 30, ov_rgba(0x7A, 0xC2, 0x83, 36), ov_rgba(0x7A, 0xC2, 0x83, 170), COL_EMERALD, lbl, false);
        } else {
            const char *lbl = "READ-ONLY  •  NAND PROTECTED";
            int pw = ov_text_width(OV_FONT_BOLD, 13.0f, lbl) + 16 + 22;
            draw_pill(c, 1252 - pw, 21, 30, ov_rgba(0xD9, 0xB4, 0x5A, 34), ov_rgba(0xD9, 0xB4, 0x5A, 170), COL_AMBER, lbl, true);
        }
    } else {
        const char *lbl = "SD CARD  •  WRITABLE";
        int pw = ov_text_width(OV_FONT_BOLD, 13.0f, lbl) + 22;
        draw_pill(c, 1252 - pw, 21, 30, ov_rgba(0x6F, 0xA8, 0x9B, 36), ov_rgba(0xC8, 0xB5, 0x7A, 180), COL_CYAN, lbl, false);
    }
}

static void draw_file_browser(OvCanvas *c, const AppState *st) {
    const char *cur = st->cur_path[st->active_tab];

    // Breadcrumb strip
    ov_fill_rrect(c, 28, 168, 1224, 40, 10.0f, COL_CARD_DARK);
    ov_stroke_rrect(c, 28, 168, 1224, 40, 10.0f, 1.0f, COL_CARD_BORDER);

    ov_draw_text(c, OV_FONT_BOLD, 13.0f, 44, 181, COL_TEXT_MUTED, "PATH");
    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 15.0f, 92, 180, 680, COL_TEXT_PRI, cur);

    char count_buf[96];
    if (st->active_tab == TAB_USER && !ov_is_user_safe_zone_dir(cur)) {
        snprintf(count_buf, sizeof(count_buf), "%d items  •  Open project_spider/ for write access", st->entry_count);
    } else if (st->active_tab == TAB_USER) {
        snprintf(count_buf, sizeof(count_buf), "%d items  •  Safe Zone (full R/W & USB-C target)", st->entry_count);
    } else {
        snprintf(count_buf, sizeof(count_buf), "%d items  •  Press X to copy to user:/project_spider/", st->entry_count);
    }
    ov_draw_text_right(c, OV_FONT_REGULAR, 13.5f, 1236, 181, COL_TEXT_SEC, count_buf);

    // Main file list card
    int card_x = 28, card_y = 216, card_w = 1224, card_h = 436;
    ov_fill_rrect(c, card_x, card_y, card_w, card_h, 14.0f, COL_CARD);
    ov_stroke_rrect(c, card_x, card_y, card_w, card_h, 14.0f, 1.0f, COL_CARD_BORDER);

    // Table header
    ov_fill_rect(c, card_x + 1, card_y + 34, card_w - 2, 1, COL_CARD_BORDER);
    ov_draw_text(c, OV_FONT_BOLD, 12.0f, card_x + 56, card_y + 11, COL_TEXT_MUTED, "NAME");
    ov_draw_text(c, OV_FONT_BOLD, 12.0f, card_x + 860, card_y + 11, COL_TEXT_MUTED, "STATUS");
    ov_draw_text_right(c, OV_FONT_BOLD, 12.0f, card_x + card_w - 36, card_y + 11, COL_TEXT_MUTED, "SIZE");

    if (st->active_tab == TAB_USER && !st->user_info.mounted) {
        ov_draw_text_center(c, OV_FONT_BOLD, 18.0f, card_x + card_w / 2, card_y + 185, COL_ROSE,
                            "USER (BIS 30) partition is not mounted");
        char detail[128];
        snprintf(detail, sizeof(detail), "fsOpenBisFileSystem returned 0x%08X — SD CARD tab remains fully usable (press R).",
                 st->user_info.mount_error);
        ov_draw_text_center(c, OV_FONT_REGULAR, 14.5f, card_x + card_w / 2, card_y + 218, COL_TEXT_SEC, detail);
        return;
    }

    if (st->entry_count == 0) {
        ov_draw_text_center(c, OV_FONT_BOLD, 17.0f, card_x + card_w / 2, card_y + 190, COL_TEXT_SEC,
                            "This folder is empty");
        ov_draw_text_center(c, OV_FONT_REGULAR, 14.0f, card_x + card_w / 2, card_y + 220, COL_TEXT_MUTED,
                            "Press ZL for OpenMTP USB Transfer, ZR to create a folder, or R to copy from SD CARD.");
        return;
    }

    int row_y0 = card_y + 42;
    int row_h = 40;
    int row_gap = 3;
    int visible = st->entry_count - st->scroll_offset;
    if (visible > OV_VISIBLE_ROWS) visible = OV_VISIBLE_ROWS;

    for (int i = 0; i < visible; ++i) {
        int idx = st->scroll_offset + i;
        const FileEntry *e = &st->entries[idx];
        bool sel = (idx == st->selected);
        int ry = row_y0 + i * (row_h + row_gap);
        int rx = card_x + 12;
        int rw = card_w - 34;

        if (sel) {
            ov_fill_rrect(c, rx, ry, rw, row_h, 9.0f, COL_ROW_SEL);
            ov_stroke_rrect(c, rx, ry, rw, row_h, 9.0f, 1.2f, COL_ROW_HOVER_BD);
            ov_fill_rrect(c, rx + 2, ry + 7, 4, row_h - 14, 2.0f, COL_CYAN);
        } else if (i % 2 == 1) {
            ov_fill_rrect(c, rx, ry, rw, row_h, 8.0f, ov_rgba(255, 255, 255, 6));
        }

        // Icon
        int ix = rx + 16;
        int iy = ry + 10;
        if (e->is_dir) {
            uint32_t fcol = COL_CYAN;
            if (e->is_safe_zone_root) fcol = COL_EMERALD;
            else if (e->is_protected) fcol = COL_AMBER;
            ov_icon_folder(c, ix, iy, 20, fcol);
        } else {
            uint32_t fcol = COL_TEXT_SEC;
            if (ends_with_ci(e->name, ".nro")) fcol = COL_CYAN;
            else if (ends_with_ci(e->name, ".bin") || ends_with_ci(e->name, ".pkg") || ends_with_ci(e->name, ".xex")) fcol = COL_PURPLE;
            else if (ends_with_ci(e->name, ".txt") || ends_with_ci(e->name, ".log") || ends_with_ci(e->name, ".toml")) fcol = COL_EMERALD;
            ov_icon_file(c, ix, iy, 20, fcol, COL_CARD_DARK);
        }

        // Name
        uint32_t name_col = sel ? COL_TEXT_PRI : (e->is_protected ? ov_rgb(0xB7, 0xC6, 0xB0) : COL_TEXT_PRI);
        ov_draw_text_ellipsis(c, e->is_dir ? OV_FONT_BOLD : OV_FONT_REGULAR, 15.5f,
                              rx + 48, ry + 11, 760, name_col, e->name);

        // Status / Type pill
        int sx = card_x + 860;
        if (e->is_safe_zone_root) {
            draw_pill(c, sx, ry + 8, 24, ov_rgba(0x7A, 0xC2, 0x83, 36), ov_rgba(0x7A, 0xC2, 0x83, 160), COL_EMERALD, "SAFE ZONE", false);
        } else if (e->is_protected) {
            draw_pill(c, sx, ry + 8, 24, ov_rgba(0xD9, 0xB4, 0x5A, 28), ov_rgba(0xD9, 0xB4, 0x5A, 140), COL_AMBER, "READ-ONLY", true);
        } else if (e->is_dir) {
            draw_pill(c, sx, ry + 8, 24, ov_rgba(0x6F, 0xA8, 0x9B, 28), ov_rgba(0x6F, 0xA8, 0x9B, 110), COL_CYAN, "FOLDER", false);
        } else {
            ov_draw_text(c, OV_FONT_REGULAR, 13.5f, sx + 4, ry + 12, COL_TEXT_MUTED, "FILE");
        }

        // Size
        if (e->is_dir) {
            ov_draw_text_right(c, OV_FONT_REGULAR, 14.5f, card_x + card_w - 36, ry + 11, COL_TEXT_MUTED, "--");
        } else {
            char sz[32];
            ov_format_bytes(e->size, sz, sizeof(sz));
            ov_draw_text_right(c, OV_FONT_REGULAR, 14.5f, card_x + card_w - 36, ry + 11,
                               sel ? COL_TEXT_PRI : COL_TEXT_SEC, sz);
        }
    }

    // Scrollbar if needed
    if (st->entry_count > OV_VISIBLE_ROWS) {
        int sb_x = card_x + card_w - 14;
        int sb_y = row_y0;
        int sb_h = OV_VISIBLE_ROWS * (row_h + row_gap) - row_gap;
        ov_fill_rrect(c, sb_x, sb_y, 5, sb_h, 2.5f, ov_rgb(0x14, 0x1E, 0x16));
        float thumb_ratio = (float)OV_VISIBLE_ROWS / (float)st->entry_count;
        int thumb_h = (int)(sb_h * thumb_ratio);
        if (thumb_h < 28) thumb_h = 28;
        int max_scroll = st->entry_count - OV_VISIBLE_ROWS;
        int thumb_y = sb_y + (int)((float)(sb_h - thumb_h) * ((float)st->scroll_offset / (float)max_scroll));
        ov_fill_rrect(c, sb_x, thumb_y, 5, thumb_h, 2.5f, COL_CYAN);
    }
}

static void draw_footer(OvCanvas *c, const AppState *st) {
    ov_fill_rect(c, 0, 662, OV_SCREEN_W, 58, ov_rgba(0x12, 0x1C, 0x15, 235));
    ov_fill_rect(c, 0, 662, OV_SCREEN_W, 1, COL_CARD_BORDER);

    const char *cur = st->cur_path[st->active_tab];
    bool can_write = ov_can_write_in_dir(cur);
    bool can_copy = (st->active_tab == TAB_SD && st->entry_count > 0 && st->user_info.mounted);
    bool can_del = false;
    if (st->entry_count > 0 && st->selected >= 0 && st->selected < st->entry_count) {
        char full[OV_MAX_PATH];
        ov_join_path(cur, st->entries[st->selected].name, full, sizeof(full));
        can_del = ov_can_delete_path(full);
    }

    int x = 28;
    int y = 679;
    x = draw_btn_hint(c, x, y, "A",  "Open", true);
    x = draw_btn_hint(c, x, y, "B",  "Back", true);
    x = draw_btn_hint(c, x, y, "X",  "Copy to Safe Zone", can_copy);
    x = draw_btn_hint(c, x, y, "Y",  "Delete", can_del);
    x = draw_btn_hint(c, x, y, "ZR", "New Folder", can_write);
    x = draw_btn_hint(c, x, y, "ZL", "MTP (Mac)", st->user_info.mounted || st->sd_info.mounted);
    (void)draw_btn_hint(c, x, y, "+", "Exit", true);

    ov_draw_text_right(c, OV_FONT_REGULAR, 13.0f, 1252, 684, COL_TEXT_MUTED,
                       "Port made by CATLANTERN with Grok Bot");
}

static void draw_mtp_modal(OvCanvas *c, const AppState *st) {
    ov_fill_rect(c, 0, 0, OV_SCREEN_W, OV_SCREEN_H, ov_rgba(0x0C, 0x14, 0x0E, 205));

    int mw = 800, mh = 474;
    int mx = (OV_SCREEN_W - mw) / 2;
    int my = (OV_SCREEN_H - mh) / 2;

    ov_draw_glow(c, mx + mw * 0.5f, my + 80.0f, 360.0f, 150.0f, COL_CYAN, 0.14f);
    ov_fill_rrect(c, mx, my, mw, mh, 18.0f, ov_rgb(0x1E, 0x2C, 0x20));
    ov_stroke_rrect(c, mx, my, mw, mh, 18.0f, 1.5f, ov_rgba(0xC8, 0xB5, 0x7A, 185));

    // Top icon + title
    ov_fill_rrect(c, mx + 28, my + 24, 48, 48, 12.0f, ov_rgba(0x6F, 0xA8, 0x9B, 36));
    ov_icon_usb(c, mx + 38, my + 34, 28, COL_CYAN);
    ov_draw_text(c, OV_FONT_BOLD, 22.0f, mx + 90, my + 25, COL_TEXT_PRI, "MTP Server (OpenMTP Ready)");
    ov_draw_text(c, OV_FONT_REGULAR, 13.5f, mx + 90, my + 52, COL_TEXT_SEC,
                 "macOS OpenMTP / libmtp compatible  •  64-bit >4 GB files supported");

    // Sandboxed pill
    const char *tgt = "NAND SANDBOXED";
    int tw = ov_text_width(OV_FONT_BOLD, 13.0f, tgt) + 16 + 22;
    draw_pill(c, mx + mw - 28 - tw, my + 32, 30, ov_rgba(0x7A, 0xC2, 0x83, 34), ov_rgba(0x7A, 0xC2, 0x83, 165), COL_EMERALD, tgt, true);

    ov_fill_rect(c, mx + 28, my + 86, mw - 56, 1, COL_CARD_BORDER);

    // Exposed storages row (two compact chips)
    int sw = (mw - 56 - 12) / 2;
    int sy = my + 98;
    ov_fill_rrect(c, mx + 28, sy, sw, 38, 9.0f, ov_rgba(0x7A, 0xC2, 0x83, 24));
    ov_stroke_rrect(c, mx + 28, sy, sw, 38, 9.0f, 1.0f, ov_rgba(0x7A, 0xC2, 0x83, 120));
    ov_icon_chip(c, mx + 40, sy + 10, 18, COL_EMERALD);
    ov_draw_text(c, OV_FONT_BOLD, 13.0f, mx + 66, sy + 11, COL_TEXT_PRI,
                 st->mtp.user_exposed ? "1: Project Spider (NAND)  →  user:/project_spider/" : "1: Project Spider (NAND)  —  Not Mounted");

    int sx2 = mx + 28 + sw + 12;
    ov_fill_rrect(c, sx2, sy, sw, 38, 9.0f, ov_rgba(0xC8, 0xB5, 0x7A, 24));
    ov_stroke_rrect(c, sx2, sy, sw, 38, 9.0f, 1.0f, ov_rgba(0xC8, 0xB5, 0x7A, 120));
    ov_icon_sd(c, sx2 + 12, sy + 10, 18, COL_PURPLE);
    ov_draw_text(c, OV_FONT_BOLD, 13.0f, sx2 + 38, sy + 11, COL_TEXT_PRI,
                 st->mtp.sd_exposed ? "2: SD Card  →  sdmc:/" : "2: SD Card  —  Not Mounted");

    // Status banner
    uint32_t dot_col = COL_CYAN;
    if (st->mtp.has_error) dot_col = COL_ROSE;
    else if (st->mtp.session_open || st->mtp.transferring) dot_col = COL_EMERALD;

    ov_fill_rrect(c, mx + 28, my + 148, mw - 56, 44, 10.0f, COL_CARD_DARK);
    ov_fill_circle(c, mx + 50, my + 170.0f, 6.0f, dot_col);
    ov_draw_text(c, OV_FONT_BOLD, 15.0f, mx + 68, my + 161, COL_TEXT_PRI,
                 st->mtp.status_text[0] ? st->mtp.status_text : "MTP Ready — Plug USB-C into Mac and open OpenMTP");

    // Op badge on right of status banner
    const char *op = st->mtp.op_label[0] ? st->mtp.op_label : "WAITING";
    int opw = ov_text_width(OV_FONT_BOLD, 12.0f, op) + 20;
    uint32_t op_col = st->mtp.transferring ? COL_CYAN : (st->mtp.session_open ? COL_EMERALD : COL_TEXT_SEC);
    ov_fill_rrect(c, mx + mw - 40 - opw, my + 158, opw, 24, 12.0f, ov_rgba(0x26, 0x37, 0x28, 255));
    ov_draw_text_center(c, OV_FONT_BOLD, 12.0f, mx + mw - 40 - opw / 2, my + 163, op_col, op);

    // Current file + active storage + progress bar
    char hdr_lbl[112];
    if (st->mtp.active_storage[0]) {
        snprintf(hdr_lbl, sizeof(hdr_lbl), "ACTIVE STORAGE: %s", st->mtp.active_storage);
    } else {
        snprintf(hdr_lbl, sizeof(hdr_lbl), "CURRENT TRANSFER");
    }
    ov_draw_text(c, OV_FONT_BOLD, 12.0f, mx + 28, my + 208, COL_TEXT_MUTED, hdr_lbl);

    const char *fname = st->mtp.current_file[0]
        ? st->mtp.current_file
        : "Open OpenMTP on Mac and drag files into '1: Project Spider (NAND)'";
    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 15.5f, mx + 28, my + 228, mw - 140, COL_TEXT_PRI, fname);

    double pct = 0.0;
    if (st->mtp.file_bytes_total > 0) {
        pct = (double)st->mtp.file_bytes_done / (double)st->mtp.file_bytes_total;
        if (pct > 1.0) pct = 1.0;
    }
    char pct_s[16];
    snprintf(pct_s, sizeof(pct_s), "%.1f%%", pct * 100.0);
    ov_draw_text_right(c, OV_FONT_BOLD, 16.0f, mx + mw - 28, my + 227, COL_CYAN, pct_s);

    int bx = mx + 28, by = my + 258, bw = mw - 56, bh = 14;
    ov_fill_rrect(c, bx, by, bw, bh, 7.0f, ov_rgb(0x12, 0x1C, 0x15));
    int fw = (int)(bw * pct);
    if (fw > 0) {
        if (fw < 14) fw = 14;
        ov_fill_rrect_hgrad(c, bx, by, fw, bh, 7.0f, COL_CYAN, COL_EMERALD);
    }

    // 3 Metric cards
    int cw = (mw - 56 - 24) / 3;
    int cy = my + 288;
    int ch = 76;
    char v1[96], v2[64], v3[64];
    char done_s[32], tot_s[32];
    ov_format_bytes(st->mtp.file_bytes_done, done_s, sizeof(done_s));
    ov_format_bytes(st->mtp.file_bytes_total, tot_s, sizeof(tot_s));
    if (st->mtp.file_bytes_total > 0) snprintf(v1, sizeof(v1), "%s / %s", done_s, tot_s);
    else ov_format_bytes(st->mtp.session_bytes, v1, sizeof(v1));

    snprintf(v2, sizeof(v2), "%.1f MB/s", st->mtp.speed_mbps);
    snprintf(v3, sizeof(v3), "%u file%s", st->mtp.files_transferred, st->mtp.files_transferred == 1 ? "" : "s");

    const char *labels[3] = { "TRANSFERRED", "TRANSFER SPEED", "SESSION FILES" };
    const char *vals[3]   = { v1, v2, v3 };
    uint32_t vcols[3]     = { COL_TEXT_PRI, COL_CYAN, COL_EMERALD };

    for (int i = 0; i < 3; ++i) {
        int cx = mx + 28 + i * (cw + 12);
        ov_fill_rrect(c, cx, cy, cw, ch, 12.0f, COL_CARD_DARK);
        ov_stroke_rrect(c, cx, cy, cw, ch, 12.0f, 1.0f, COL_CARD_BORDER);
        ov_draw_text(c, OV_FONT_BOLD, 11.5f, cx + 16, cy + 14, COL_TEXT_MUTED, labels[i]);
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 18.0f, cx + 16, cy + 38, cw - 28, vcols[i], vals[i]);
    }

    // Mac OpenMTP tip
    ov_fill_rrect(c, mx + 28, my + 380, mw - 56, 36, 8.0f, ov_rgba(0x6E, 0x8F, 0x63, 28));
    ov_draw_text(c, OV_FONT_REGULAR, 13.0f, mx + 42, my + 390, COL_TEXT_SEC,
                 "macOS tip: Open OpenMTP  →  select '1: Project Spider (NAND)'  →  drag & drop up to 200+ GB");

    // Bottom button
    (void)draw_btn_hint(c, mx + mw - 216, my + mh - 38, "B", "Stop MTP & Close", true);
    ov_draw_text(c, OV_FONT_REGULAR, 12.5f, mx + 28, my + mh - 34, COL_TEXT_MUTED,
                 "USB MTP 057E:201D  •  Contents, save & Album are completely hidden");
}

static void draw_progress_modal(OvCanvas *c, const AppState *st) {
    ov_fill_rect(c, 0, 0, OV_SCREEN_W, OV_SCREEN_H, ov_rgba(0x0C, 0x14, 0x0E, 200));
    int mw = 680, mh = 270;
    int mx = (OV_SCREEN_W - mw) / 2;
    int my = (OV_SCREEN_H - mh) / 2;

    ov_fill_rrect(c, mx, my, mw, mh, 16.0f, ov_rgb(0x1E, 0x2C, 0x20));
    ov_stroke_rrect(c, mx, my, mw, mh, 16.0f, 1.4f, COL_CYAN);

    ov_draw_text(c, OV_FONT_BOLD, 20.0f, mx + 28, my + 24, COL_TEXT_PRI,
                 st->progress.title[0] ? st->progress.title : "Copying to Safe Zone...");
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.5f, mx + 28, my + 60, mw - 56, COL_TEXT_SEC,
                          st->progress.current_file);

    double pct = st->progress.bytes_total > 0
        ? (double)st->progress.bytes_done / (double)st->progress.bytes_total
        : 0.0;
    if (pct > 1.0) pct = 1.0;

    int bx = mx + 28, by = my + 104, bw = mw - 56, bh = 14;
    ov_fill_rrect(c, bx, by, bw, bh, 7.0f, ov_rgb(0x12, 0x1C, 0x15));
    int fw = (int)(bw * pct);
    if (fw > 0) {
        if (fw < 14) fw = 14;
        ov_fill_rrect_hgrad(c, bx, by, fw, bh, 7.0f, COL_CYAN, COL_EMERALD);
    }

    char d_s[32], t_s[32], info_s[128];
    ov_format_bytes(st->progress.bytes_done, d_s, sizeof(d_s));
    ov_format_bytes(st->progress.bytes_total, t_s, sizeof(t_s));
    snprintf(info_s, sizeof(info_s), "%s / %s  (%.1f%%)   •   %.1f MB/s",
             d_s, t_s, pct * 100.0, st->progress.speed_mbps);
    ov_draw_text(c, OV_FONT_BOLD, 15.0f, mx + 28, my + 134, COL_TEXT_PRI, info_s);

    char f_s[64];
    snprintf(f_s, sizeof(f_s), "Files: %u / %u", st->progress.files_done, st->progress.files_total);
    ov_draw_text(c, OV_FONT_REGULAR, 13.5f, mx + 28, my + 164, COL_TEXT_SEC, f_s);

    (void)draw_btn_hint(c, mx + mw - 140, my + mh - 46, "B", "Cancel", true);
}

static void draw_delete_modal(OvCanvas *c, const AppState *st) {
    ov_fill_rect(c, 0, 0, OV_SCREEN_W, OV_SCREEN_H, ov_rgba(0x0C, 0x14, 0x0E, 200));
    int mw = 580, mh = 230;
    int mx = (OV_SCREEN_W - mw) / 2;
    int my = (OV_SCREEN_H - mh) / 2;

    ov_fill_rrect(c, mx, my, mw, mh, 16.0f, ov_rgb(0x1E, 0x2C, 0x20));
    ov_stroke_rrect(c, mx, my, mw, mh, 16.0f, 1.5f, COL_ROSE);

    ov_draw_text(c, OV_FONT_BOLD, 20.0f, mx + 28, my + 24, COL_ROSE,
                 st->confirm_target_is_dir ? "Delete Folder Recursively?" : "Delete File?");
    ov_draw_text(c, OV_FONT_REGULAR, 14.5f, mx + 28, my + 62, COL_TEXT_SEC,
                 "This action cannot be undone. Target path:");

    ov_fill_rrect(c, mx + 28, my + 92, mw - 56, 42, 9.0f, COL_CARD_DARK);
    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 14.5f, mx + 42, my + 104, mw - 84, COL_TEXT_PRI,
                          st->confirm_target_path);

    int bx = mx + 28;
    bx = draw_btn_hint(c, bx, my + mh - 50, "A", "Confirm Delete", true);
    (void)draw_btn_hint(c, bx + 16, my + mh - 50, "B", "Cancel", true);
}

static void draw_new_folder_modal(OvCanvas *c, const AppState *st) {
    ov_fill_rect(c, 0, 0, OV_SCREEN_W, OV_SCREEN_H, ov_rgba(0x0C, 0x14, 0x0E, 200));
    int mw = 520, mh = 376;
    int mx = (OV_SCREEN_W - mw) / 2;
    int my = (OV_SCREEN_H - mh) / 2;

    ov_fill_rrect(c, mx, my, mw, mh, 16.0f, ov_rgb(0x1E, 0x2C, 0x20));
    ov_stroke_rrect(c, mx, my, mw, mh, 16.0f, 1.5f, COL_EMERALD);

    ov_draw_text(c, OV_FONT_BOLD, 20.0f, mx + 28, my + 22, COL_TEXT_PRI, "Create New Folder");
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.0f, mx + 28, my + 50, mw - 56, COL_TEXT_SEC,
                          st->cur_path[st->active_tab]);

    for (int i = 0; i < OV_FOLDER_PRESET_COUNT; ++i) {
        int ry = my + 82 + i * 38;
        bool sel = (i == st->new_folder_preset_idx);
        if (sel) {
            ov_fill_rrect(c, mx + 24, ry, mw - 48, 34, 8.0f, COL_ROW_SEL);
            ov_stroke_rrect(c, mx + 24, ry, mw - 48, 34, 8.0f, 1.2f, COL_EMERALD);
        }
        ov_icon_folder(c, mx + 36, ry + 8, 18, sel ? COL_EMERALD : COL_TEXT_SEC);
        ov_draw_text(c, sel ? OV_FONT_BOLD : OV_FONT_REGULAR, 15.0f, mx + 64, ry + 8,
                     sel ? COL_TEXT_PRI : COL_TEXT_SEC, OV_FOLDER_PRESETS[i]);
    }

    int bx = mx + 28;
    bx = draw_btn_hint(c, bx, my + mh - 46, "A", "Create", true);
    (void)draw_btn_hint(c, bx + 16, my + mh - 46, "B", "Cancel", true);
}

void ov_ui_render(uint32_t *fb_pixels, int stride_px, const AppState *st) {
    OvCanvas canvas = {
        .pixels = fb_pixels,
        .width = OV_SCREEN_W,
        .height = OV_SCREEN_H,
        .stride_px = stride_px,
    };
    OvCanvas *c = &canvas;

    // 1. Deep slate gradient backdrop + subtle ambient cyan glow
    ov_draw_damask_bg(c);
    ov_draw_glow(c, 220.0f, 40.0f, 460.0f, 180.0f, COL_CYAN, 0.08f);
    ov_draw_glow(c, 1080.0f, 60.0f, 380.0f, 160.0f, COL_EMERALD, 0.05f);

    // 2. Header
    draw_header(c, st);

    // 3. Dual Capacity Cards
    draw_capacity_card(c, 28, 76, 604, 82,
                       "Internal Storage (USER)", "BIS Partition 30  •  Safe Zone: user:/project_spider/",
                       true, st->active_tab == TAB_USER, &st->user_info);
    draw_capacity_card(c, 648, 76, 604, 82,
                       "microSD Card (sdmc:)", "Removable Storage  •  Press X to copy into USER",
                       false, st->active_tab == TAB_SD, &st->sd_info);

    // 4. File Browser
    draw_file_browser(c, st);

    // 5. Footer
    draw_footer(c, st);

    // 6. Active Modal
    if (st->modal == MODAL_MTP)            draw_mtp_modal(c, st);
    else if (st->modal == MODAL_PROGRESS)  draw_progress_modal(c, st);
    else if (st->modal == MODAL_CONFIRM_DELETE) draw_delete_modal(c, st);
    else if (st->modal == MODAL_NEW_FOLDER)     draw_new_folder_modal(c, st);

    // 7. Toast Notification
    if (st->toast.frames_left > 0 && st->toast.text[0]) {
        int tw = ov_text_width(OV_FONT_BOLD, 14.5f, st->toast.text) + 42;
        if (tw > 860) tw = 860;
        int tx = (OV_SCREEN_W - tw) / 2;
        int ty = 18;
        ov_fill_rrect(c, tx, ty, tw, 38, 19.0f, ov_rgb(0x1E, 0x2C, 0x20));
        ov_stroke_rrect(c, tx, ty, tw, 38, 19.0f, 1.5f, st->toast.accent_color);
        ov_draw_text_center(c, OV_FONT_BOLD, 14.5f, OV_SCREEN_W / 2, ty + 10, COL_TEXT_PRI, st->toast.text);
    }
}
