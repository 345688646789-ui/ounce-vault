#include "ov_v2.h"
#include "ov_gfx.h"
#include "ov_safety.h"
#include "ov_ui.h"
#include <stdio.h>
#include <string.h>

#define C_BG_TOP    0xFF190F0Bu
#define C_BG_BOT    0xFF22140Du
#define C_CARD      0xFF2D1B14u
#define C_BORDER    0xFF3B291Eu
#define C_CYAN      0xFFF8BD38u
#define C_EMERALD   0xFF81B910u
#define C_AMBER     0xFF0B9EF5u
#define C_ROSE      0xFF5E3FF4u
#define C_PURPLE    0xFFFA8BA7u
#define C_PRI       0xFFF9F5F1u
#define C_SEC       0xFFB8A394u
#define C_MUTED     0xFF8B7464u

static const char *TAB_NAMES[V2_TAB_COUNT] = { "USB (OpenMTP)", "NAND .nup", "NAND .nro", "Forwarders", "Files" };

static int btn(OvCanvas *c, int x, int y, const char *b, const char *label) {
    int bw = ov_text_width(OV_FONT_BOLD, 13.0f, b) + 14;
    if (bw < 24) bw = 24;
    ov_fill_rrect(c, x, y, bw, 24, 6.0f, ov_rgb(30, 41, 59));
    ov_stroke_rrect(c, x, y, bw, 24, 6.0f, 1.0f, ov_rgb(71, 85, 105));
    ov_draw_text_center(c, OV_FONT_BOLD, 13.0f, x + bw / 2, y + 5, C_PRI, b);
    int lw = ov_text_width(OV_FONT_REGULAR, 14.0f, label);
    ov_draw_text(c, OV_FONT_REGULAR, 14.0f, x + bw + 7, y + 4, C_SEC, label);
    return x + bw + 7 + lw + 18;
}

static void pill(OvCanvas *c, int right, int y, const char *label, uint32_t col) {
    int tw = ov_text_width(OV_FONT_BOLD, 13.0f, label);
    int w = tw + 22;
    ov_fill_rrect(c, right - w, y, w, 30, 15.0f, (col & 0x00FFFFFF) | 0x20000000);
    ov_stroke_rrect(c, right - w, y, w, 30, 15.0f, 1.2f, (col & 0x00FFFFFF) | 0xAA000000);
    ov_draw_text(c, OV_FONT_BOLD, 13.0f, right - w + 11, y + 7, col, label);
}

static void header(OvCanvas *c, const V2State *v) {
    ov_icon_vault(c, 28, 14, 40, C_CYAN, C_EMERALD);
    ov_draw_text(c, OV_FONT_BOLD, 23.0f, 80, 13, C_PRI, "OunceVault");
    ov_draw_text(c, OV_FONT_REGULAR, 12.5f, 81, 39, C_MUTED, "v2.0.0-b1  •  Port made by CATLANTERN with Grok Bot");

    int sx = 470, sy = 14, sw = 780, sh = 42;
    ov_fill_rrect(c, sx, sy, sw, sh, 12.0f, C_CARD);
    ov_stroke_rrect(c, sx, sy, sw, sh, 12.0f, 1.0f, C_BORDER);
    int tw = (sw - 8) / V2_TAB_COUNT;
    for (int i = 0; i < V2_TAB_COUNT; i++) {
        int tx = sx + 4 + i * tw;
        bool act = (int)v->tab == i;
        if (act) {
            ov_fill_rrect(c, tx, sy + 4, tw - 2, sh - 8, 9.0f, ov_rgba(56, 189, 248, 38));
            ov_stroke_rrect(c, tx, sy + 4, tw - 2, sh - 8, 9.0f, 1.2f, ov_rgba(56, 189, 248, 170));
        }
        ov_draw_text_center(c, OV_FONT_BOLD, 15.0f, tx + (tw - 2) / 2, sy + 12, act ? C_PRI : C_SEC, TAB_NAMES[i]);
    }
    // L / R markers
    ov_draw_text_right(c, OV_FONT_BOLD, 13.0f, sx - 10, sy + 13, C_MUTED, "L ◀");
}

static void card(OvCanvas *c, int x, int y, int w, int h) {
    ov_fill_rrect(c, x, y, w, h, 14.0f, C_CARD);
    ov_stroke_rrect(c, x, y, w, h, 14.0f, 1.0f, C_BORDER);
}

static void space_line(OvCanvas *c, int x, int y, const char *label, const StorageInfo *si, bool sd) {
    char f[32], t[32], s[128];
    if (!si->mounted) {
        snprintf(s, sizeof(s), "%s: not mounted (0x%08X)", label, si->mount_error);
        ov_draw_text(c, OV_FONT_BOLD, 15.0f, x, y, C_ROSE, s);
        return;
    }
    ov_format_bytes(si->free_bytes, f, sizeof(f));
    ov_format_bytes(si->total_bytes, t, sizeof(t));
    snprintf(s, sizeof(s), "%s: %s free of %s", label, f, t);
    ov_draw_text(c, OV_FONT_BOLD, 15.0f, x, y, sd ? C_PURPLE : C_CYAN, s);
    if (si->total_bytes) {
        int bw = 220;
        double used = 1.0 - (double)si->free_bytes / (double)si->total_bytes;
        if (used < 0) used = 0;
        if (used > 1) used = 1;
        ov_fill_rrect(c, x + 330, y + 5, bw, 8, 4.0f, ov_rgb(30, 41, 59));
        int fw = (int)(bw * used);
        if (fw > 0) ov_fill_rrect(c, x + 330, y + 5, fw, 8, 4.0f, sd ? C_PURPLE : C_CYAN);
    }
}

static void progress_bar(OvCanvas *c, int x, int y, int w, int h, double frac, uint32_t col) {
    if (frac < 0) frac = 0;
    if (frac > 1) frac = 1;
    ov_fill_rrect(c, x, y, w, h, h / 2.0f, ov_rgb(30, 41, 59));
    int fw = (int)(w * frac);
    if (fw >= h) ov_fill_rrect(c, x, y, fw, h, h / 2.0f, col);
    else if (fw > 0) ov_fill_rect(c, x, y, fw, h, col);
}

// ---------------- USB ----------------
static void draw_usb(OvCanvas *c, const V2State *v) {
    const OvMtpState *m = &v->fs.mtp;
    card(c, 28, 76, 1224, 110);
    ov_icon_usb(c, 52, 98, 60, v->usb_running ? C_EMERALD : C_MUTED);
    const char *status;
    uint32_t col;
    if (v->usb_failed) { status = "MTP responder failed to start"; col = C_ROSE; }
    else if (!v->usb_running) { status = "MTP stopped"; col = C_MUTED; }
    else if (m->has_error) { status = m->status_text; col = C_ROSE; }
    else if (m->transferring) { status = m->status_text; col = C_CYAN; }
    else if (m->session_open) { status = "Connected to OpenMTP"; col = C_EMERALD; }
    else { status = "MTP Ready — plug USB-C into Mac and open OpenMTP"; col = C_EMERALD; }
    ov_draw_text(c, OV_FONT_BOLD, 26.0f, 132, 92, col, status);
    ov_draw_text(c, OV_FONT_REGULAR, 15.0f, 132, 132, C_SEC,
                 "Native USB MTP responder (VID 057E / PID 201D), same as OunceVault v1.1.0");
    if (v->usb_running) pill(c, 1228, 92, m->session_open ? "USB SESSION OPEN" : "WAITING FOR USB", m->session_open ? C_EMERALD : C_AMBER);

    card(c, 28, 200, 604, 150);
    ov_draw_text(c, OV_FONT_BOLD, 19.0f, 52, 216, C_PRI, "1: Project Spider (NAND)");
    ov_draw_text(c, OV_FONT_REGULAR, 14.5f, 52, 246, C_SEC, "Sandboxed to user:/project_spider/ only");
    ov_draw_text(c, OV_FONT_BOLD, 15.0f, 52, 276, m->user_exposed && v->usb_running ? C_EMERALD : C_MUTED,
                 m->user_exposed && v->usb_running ? "Exposed over USB" : "Not exposed");
    space_line(c, 52, 308, "USER", &v->fs.user_info, false);

    card(c, 648, 200, 604, 150);
    ov_draw_text(c, OV_FONT_BOLD, 19.0f, 672, 216, C_PRI, "2: SD Card");
    ov_draw_text(c, OV_FONT_REGULAR, 14.5f, 672, 246, C_SEC, "sdmc:/ (whole microSD card)");
    ov_draw_text(c, OV_FONT_BOLD, 15.0f, 672, 276, m->sd_exposed && v->usb_running ? C_EMERALD : C_MUTED,
                 m->sd_exposed && v->usb_running ? "Exposed over USB" : "Not exposed");
    space_line(c, 672, 308, "SD", &v->fs.sd_info, true);

    card(c, 28, 364, 1224, 270);
    ov_draw_text(c, OV_FONT_BOLD, 18.0f, 52, 380, C_PRI, "Transfer");
    if (m->transferring || m->file_bytes_total) {
        char s[320];
        snprintf(s, sizeof(s), "%s  %s", m->op_label, m->active_storage);
        ov_draw_text(c, OV_FONT_BOLD, 15.0f, 52, 414, C_CYAN, s);
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 15.0f, 52, 440, 1160, C_PRI, m->current_file);
        double frac = m->file_bytes_total ? (double)m->file_bytes_done / (double)m->file_bytes_total : 0;
        progress_bar(c, 52, 470, 1176, 16, frac, C_CYAN);
        char a[32], b[32];
        ov_format_bytes(m->file_bytes_done, a, sizeof(a));
        ov_format_bytes(m->file_bytes_total, b, sizeof(b));
        snprintf(s, sizeof(s), "%s / %s   •   %.1f%%   •   %.1f MB/s", a, b, frac * 100.0, m->speed_mbps);
        ov_draw_text(c, OV_FONT_REGULAR, 15.0f, 52, 496, C_SEC, s);
    } else {
        ov_draw_text(c, OV_FONT_REGULAR, 15.0f, 52, 414, C_MUTED, "No transfer yet.");
    }
    char s[160], tot[32];
    ov_format_bytes(m->session_bytes, tot, sizeof(tot));
    snprintf(s, sizeof(s), "Session: %u files  •  %s", m->files_transferred, tot);
    ov_draw_text(c, OV_FONT_REGULAR, 15.0f, 52, 530, C_SEC, s);
    ov_draw_text(c, OV_FONT_REGULAR, 14.0f, 52, 566, C_MUTED,
                 "Leaving this tab or pressing + stops MTP cleanly (files are flushed).");
    ov_draw_text(c, OV_FONT_REGULAR, 14.0f, 52, 590, C_MUTED,
                 "Files copied into 1: Project Spider land in user:/project_spider/ — put .nro into apps/ for the NAND Launcher.");
}

// ---------------- generic list ----------------
#define LIST_ROWS 8
#define ROW_H 54

static void list_frame(OvCanvas *c, int x, int y, int w, int h) { card(c, x, y, w, h); }

// ---------------- NAND Launcher ----------------
static void draw_launcher(OvCanvas *c, const V2State *v) {
    card(c, 28, 76, 1224, 70);
    ov_draw_text(c, OV_FONT_BOLD, 17.0f, 52, 86, C_PRI, "NAND Launcher   •   " OV_APPS_DIR "/");
    char s[200], f[32];
    ov_format_bytes(v->fs.sd_info.free_bytes, f, sizeof(f));
    snprintf(s, sizeof(s), "%d .nro found   •   SD free: %s   •   run slot: " OV_RUN_SLOT, v->apps.count, f);
    ov_draw_text(c, OV_FONT_REGULAR, 14.0f, 52, 114, C_SEC, s);
    if (!v->nextload_supported) pill(c, 1228, 96, "NEXT-LOAD NOT SUPPORTED", C_ROSE);

    int lx = 28, ly = 160, lw = 760, lh = 474;
    list_frame(c, lx, ly, lw, lh);
    if (!v->apps.user_mounted) {
        ov_draw_text_center(c, OV_FONT_BOLD, 18.0f, lx + lw / 2, ly + 200, C_ROSE, "USER partition (NAND) is not mounted");
    } else if (v->apps.count == 0) {
        ov_draw_text_center(c, OV_FONT_BOLD, 18.0f, lx + lw / 2, ly + 180, C_SEC, "No .nro in " OV_APPS_DIR "/");
        ov_draw_text_center(c, OV_FONT_REGULAR, 14.5f, lx + lw / 2, ly + 212, C_MUTED, "Copy .nro files there via USB (OpenMTP) → 1: Project Spider (NAND) → apps");
    }
    for (int r = 0; r < LIST_ROWS; r++) {
        int i = v->app_scroll + r;
        if (i >= v->apps.count) break;
        const OvApp *a = &v->apps.apps[i];
        int ry = ly + 12 + r * ROW_H;
        bool sel = i == v->app_sel;
        if (sel) {
            ov_fill_rrect(c, lx + 8, ry, lw - 16, ROW_H - 6, 9.0f, ov_rgb(22, 43, 69));
            ov_stroke_rrect(c, lx + 8, ry, lw - 16, ROW_H - 6, 9.0f, 1.2f, ov_rgba(56, 189, 248, 150));
        }
        if (a->valid_nro) ov_icon_file(c, lx + 22, ry + 10, 28, C_CYAN, C_SEC);
        else ov_icon_file(c, lx + 22, ry + 10, 28, C_ROSE, C_SEC);
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 16.0f, lx + 62, ry + 5, 480, a->valid_nro ? C_PRI : C_ROSE, a->title);
        char sub[520];
        snprintf(sub, sizeof(sub), "%s%s%s", a->rel, a->author[0] ? "  •  " : "", a->author);
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.5f, lx + 62, ry + 27, 520, C_MUTED, sub);
        char sz[32];
        ov_format_bytes(a->size, sz, sizeof(sz));
        ov_draw_text_right(c, OV_FONT_BOLD, 14.0f, lx + lw - 24, ry + 14, C_SEC, sz);
    }
    if (v->apps.count > LIST_ROWS) {
        char s2[32];
        snprintf(s2, sizeof(s2), "%d / %d", v->app_sel + 1, v->apps.count);
        ov_draw_text_right(c, OV_FONT_REGULAR, 12.5f, lx + lw - 16, ly + lh - 20, C_MUTED, s2);
    }

    int dx = 804, dw = 448;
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

// ---------------- Forwarders ----------------
static void draw_forwarders(OvCanvas *c, const V2State *v) {
    const OvFwdState *f = &v->fwd;
    card(c, 28, 76, 1224, 84);
    ov_draw_text(c, OV_FONT_BOLD, 17.0f, 52, 84, C_PRI, "Forwarder builder   •   .nro on SD  →  Switch 2 .nsp");
    ov_draw_text(c, OV_FONT_REGULAR, 13.5f, 52, 110, C_AMBER,
                 "HOME forwarders can only start .nro from the SD card (sdmc:/). .nro stored only on NAND won't be found by them.");
    char s[300];
    if (f->donor_count > 0) {
        const OvDonor *d = &f->donors[f->donor_sel];
        snprintf(s, sizeof(s), "Donor main.npdm: %s  (%016llX%s)   •   donors: %d   •   built .nsp: %d",
                 d->label, (unsigned long long)d->host_pid, d->sw2 ? ", Switch 2" : ", NOT Switch 2", f->donor_count, f->built_count);
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.5f, 52, 132, 1170, d->sw2 ? C_EMERALD : C_ROSE, s);
    } else {
        ov_draw_text(c, OV_FONT_BOLD, 13.5f, 52, 132, C_ROSE,
                     "No donor main.npdm found — put a Switch 2 donor main.npdm at sdmc:/switch/ouncevault/main.npdm");
    }

    int lx = 28, ly = 174, lw = 760, lh = 460;
    list_frame(c, lx, ly, lw, lh);
    if (f->count == 0) {
        ov_draw_text_center(c, OV_FONT_BOLD, 18.0f, lx + lw / 2, ly + 200, C_SEC, "No .nro found in sdmc:/switch/");
    }
    for (int r = 0; r < LIST_ROWS; r++) {
        int i = v->fwd_scroll + r;
        if (i >= f->count) break;
        const OvFwdApp *a = &f->apps[i];
        int ry = ly + 12 + r * ROW_H;
        bool sel = i == v->fwd_sel;
        if (sel) {
            ov_fill_rrect(c, lx + 8, ry, lw - 16, ROW_H - 6, 9.0f, ov_rgb(22, 43, 69));
            ov_stroke_rrect(c, lx + 8, ry, lw - 16, ROW_H - 6, 9.0f, 1.2f, ov_rgba(56, 189, 248, 150));
        }
        ov_icon_file(c, lx + 22, ry + 10, 28, a->valid_nro && !a->has_spaces ? C_PURPLE : C_ROSE, C_SEC);
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 16.0f, lx + 62, ry + 5, 480, C_PRI, a->title);
        char sub[600];
        snprintf(sub, sizeof(sub), "sdmc:%s%s%s%s", a->sd_path, a->author[0] ? "  •  " : "", a->author,
                 a->has_spaces ? "  •  SPACES IN PATH" : "");
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.5f, lx + 62, ry + 27, 540, a->has_spaces ? C_ROSE : C_MUTED, sub);
        char sz[32];
        ov_format_bytes(a->size, sz, sizeof(sz));
        ov_draw_text_right(c, OV_FONT_BOLD, 14.0f, lx + lw - 24, ry + 14, C_SEC, sz);
    }

    int dx = 804, dw = 448;
    card(c, dx, ly, dw, lh);
    ov_draw_text(c, OV_FONT_BOLD, 17.0f, dx + 22, ly + 16, C_PRI, "Build");
    int y = ly + 54;
    if (f->count > 0 && v->fwd_sel < f->count) {
        const OvFwdApp *a = &f->apps[v->fwd_sel];
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 19.0f, dx + 22, y, dw - 44, C_PURPLE, a->title); y += 34;
        char s3[300], sz[32];
        ov_format_bytes(a->size, sz, sizeof(sz));
        snprintf(s3, sizeof(s3), "Author: %s   •   %s", a->author[0] ? a->author : "—", sz);
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 14.0f, dx + 22, y, dw - 44, C_SEC, s3); y += 24;
        snprintf(s3, sizeof(s3), "Icon: %s", a->has_icon ? "from .nro" : "default fallback");
        ov_draw_text(c, OV_FONT_REGULAR, 14.0f, dx + 22, y, C_SEC, s3); y += 24;
        snprintf(s3, sizeof(s3), "Target: sdmc:%s", a->sd_path);
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.0f, dx + 22, y, dw - 44, C_MUTED, s3); y += 34;
    }
    ov_draw_text(c, OV_FONT_REGULAR, 13.0f, dx + 22, y, C_SEC, "Output folder:"); y += 20;
    ov_draw_text(c, OV_FONT_BOLD, 13.0f, dx + 22, y, C_PRI, OV_FWD_DIR "/"); y += 34;
    ov_draw_text(c, OV_FONT_BOLD, 14.5f, dx + 22, y, C_PRI, "A: build + verify .nsp"); y += 24;
    ov_draw_text(c, OV_FONT_REGULAR, 13.0f, dx + 22, y, C_MUTED, "Y: next donor    X: rescan"); y += 24;
    ov_draw_text(c, OV_FONT_REGULAR, 13.0f, dx + 22, y, C_EMERALD, "Only builds a file. HOME / NAND"); y += 20;
    ov_draw_text(c, OV_FONT_REGULAR, 13.0f, dx + 22, y, C_EMERALD, "system databases are NOT touched."); y += 34;
    if (f->donor_count == 0) {
        ov_draw_text(c, OV_FONT_BOLD, 13.0f, dx + 22, y, C_ROSE, "Donor missing. Options:"); y += 20;
        ov_draw_text(c, OV_FONT_REGULAR, 12.5f, dx + 22, y, C_SEC, "1) sdmc:/switch/ouncevault/main.npdm"); y += 18;
        ov_draw_text(c, OV_FONT_REGULAR, 12.5f, dx + 22, y, C_SEC, "2) sdmc:/switch/seedswap/hosts/<04..>/main.npdm"); y += 26;
    }
    if (v->fwd_last[0]) {
        ov_draw_text(c, OV_FONT_BOLD, 13.0f, dx + 22, y, v->fwd_last_ok ? C_EMERALD : C_ROSE, v->fwd_last_ok ? "Last build OK:" : "Last build failed:"); y += 20;
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 12.5f, dx + 22, y, dw - 44, C_SEC, v->fwd_last);
    }
}

// ---------------- Files ----------------
// ---------------- tab 1: NAND .nup Installer & HOME Titles ----------------
static void draw_nup(OvCanvas *c, const V2State *v) {
    const OvNupState *ns = &v->nup;

    // Top status strip card: NAND free space + sig plugin badge + sub-view toggle
    card(c, 28, 76, 1224, 66);
    space_line(c, 48, 88, "Internal NAND", &v->fs.user_info, false);

    // Second line in top strip: sig plugin status
    uint32_t sig_col = C_EMERALD;
    if (ns->sig_status == OV_SIG_NEED_DEPLOY || ns->sig_status == OV_SIG_NEED_RESTART) sig_col = C_AMBER;
    else if (ns->sig_status == OV_SIG_OUTDATED || ns->sig_status == OV_SIG_OLD_HEN) sig_col = C_ROSE;
    else if (ns->sig_status == OV_SIG_UNKNOWN) sig_col = C_MUTED;
    ov_draw_text(c, OV_FONT_BOLD, 13.5f, 48, 114, sig_col, ns->sig_label[0] ? ns->sig_label : "Checking kaiHEN sig plugin...");

    // Sub-view segmented pill on right side of top strip
    int tog_x = 846, tog_y = 90, tog_w = 386, tog_h = 38;
    ov_fill_rrect(c, tog_x, tog_y, tog_w, tog_h, 10.0f, ov_rgb(17, 24, 39));
    ov_stroke_rrect(c, tog_x, tog_y, tog_w, tog_h, 10.0f, 1.0f, C_BORDER);
    int hw = (tog_w - 6) / 2;
    char l1[48], l2[48];
    snprintf(l1, sizeof(l1), "NAND .nup (%d)", ns->count);
    snprintf(l2, sizeof(l2), "HOME Titles (%d)", ns->home_count);
    for (int k = 0; k < 2; k++) {
        bool act = (k == 0) ? !ns->view_home : ns->view_home;
        int bx = tog_x + 3 + k * hw;
        if (act) {
            uint32_t ac = (k == 0) ? C_CYAN : C_EMERALD;
            ov_fill_rrect(c, bx, tog_y + 3, hw - 2, tog_h - 6, 8.0f, (ac & 0x00FFFFFF) | 0x28000000);
            ov_stroke_rrect(c, bx, tog_y + 3, hw - 2, tog_h - 6, 8.0f, 1.2f, (ac & 0x00FFFFFF) | 0xAA000000);
        }
        ov_draw_text_center(c, OV_FONT_BOLD, 14.0f, bx + (hw - 2) / 2, tog_y + 10, act ? C_PRI : C_SEC, k == 0 ? l1 : l2);
    }

    // Main content card
    int lx = 28, ly = 154, lw = 1224, lh = 488;
    card(c, lx, ly, lw, lh);

    if (!ns->view_home) {
        // ---- NAND .nup list ----
        ov_draw_text(c, OV_FONT_BOLD, 16.0f, lx + 20, ly + 15, C_PRI, "NAND .nup Game Dumps  •  user:/project_spider/");
        ov_draw_text_right(c, OV_FONT_REGULAR, 13.5f, lx + lw - 20, ly + 17, C_EMERALD, "Direct NAND → HOME (System Memory)  •  Zero SD staging");

        if (ns->count == 0) {
            ov_draw_text_center(c, OV_FONT_BOLD, 19.0f, lx + lw / 2, ly + 190, C_PRI, "No .nup game dumps found in user:/project_spider/");
            ov_draw_text_center(c, OV_FONT_REGULAR, 15.0f, lx + lw / 2, ly + 228, C_SEC,
                                "Switch to USB (OpenMTP), copy your .nup file (>4 GB supported!) into 1: Project Spider (NAND),");
            ov_draw_text_center(c, OV_FONT_REGULAR, 15.0f, lx + lw / 2, ly + 252, C_SEC,
                                "then come back here and press Y to rescan and A to install straight onto HOME.");
            return;
        }

        int rows = 6;
        for (int r = 0; r < rows; r++) {
            int i = v->nup_scroll + r;
            if (i >= ns->count) break;
            const OvNupItem *it = &ns->items[i];
            int ry = ly + 50 + r * 70;
            bool sel = (i == v->nup_sel);

            if (sel) {
                ov_fill_rrect(c, lx + 12, ry, lw - 24, 62, 11.0f, ov_rgb(22, 43, 69));
                ov_stroke_rrect(c, lx + 12, ry, lw - 24, 62, 11.0f, 1.4f, ov_rgba(56, 189, 248, 175));
                ov_fill_rrect(c, lx + 16, ry + 10, 4, 42, 2.0f, C_CYAN);
            } else {
                ov_fill_rrect(c, lx + 12, ry, lw - 24, 62, 11.0f, ov_rgba(255, 255, 255, 6));
            }

            // Left NUP badge
            uint32_t bc = !it->valid ? C_ROSE : (it->addons > 0 ? C_AMBER : C_CYAN);
            ov_fill_rrect(c, lx + 28, ry + 12, 54, 38, 9.0f, (bc & 0x00FFFFFF) | 0x22000000);
            ov_stroke_rrect(c, lx + 28, ry + 12, 54, 38, 9.0f, 1.1f, (bc & 0x00FFFFFF) | 0x99000000);
            ov_draw_text_center(c, OV_FONT_BOLD, 13.5f, lx + 55, ry + 23, bc, "NUP");

            // Title + TitleID + Version
            ov_draw_text_ellipsis(c, OV_FONT_BOLD, 17.0f, lx + 96, ry + 9, 640, C_PRI, it->name);
            char meta[220];
            if (it->valid && it->title_id) {
                snprintf(meta, sizeof(meta), "%016llX  •  %s  •  user:/project_spider/%s",
                         (unsigned long long)it->title_id,
                         it->version[0] ? it->version : "v0",
                         it->rel_path);
            } else {
                snprintf(meta, sizeof(meta), "user:/project_spider/%s%s%s",
                         it->rel_path, it->note[0] ? "  •  " : "", it->note);
            }
            ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.0f, lx + 96, ry + 36, 730, it->valid ? C_SEC : C_ROSE, meta);

            // Status pills (middle-right)
            int px = lx + lw - 210;
            if (it->already_on_home) {
                pill(c, px, ry + 16, "ON HOME", C_EMERALD);
                px -= 105;
            }
            if (it->is_split) {
                pill(c, px, ry + 16, "SPLIT", C_PURPLE);
                px -= 82;
            } else if (it->size >= 0xFFFF0000ULL) {
                pill(c, px, ry + 16, ">4 GB", C_CYAN);
                px -= 86;
            }
            if (it->addons > 0) {
                pill(c, px, ry + 16, "HAS DLC", C_AMBER);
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
    } else {
        // ---- HOME Titles list (Remove / Repair) ----
        ov_draw_text(c, OV_FONT_BOLD, 16.0f, lx + 20, ly + 15, C_PRI, "Installed HOME Titles  •  System Memory & SD");
        ov_draw_text_right(c, OV_FONT_REGULAR, 13.5f, lx + lw - 20, ly + 17, C_SEC, "A: Repair HOME record  •  Y: Remove from HOME");

        if (ns->home_count == 0) {
            ov_draw_text_center(c, OV_FONT_BOLD, 18.0f, lx + lw / 2, ly + 200, C_PRI, "No titles installed via OunceVault / SeedSwap yet");
            ov_draw_text_center(c, OV_FONT_REGULAR, 15.0f, lx + lw / 2, ly + 236, C_SEC, "Press X to switch back to NAND .nup dumps and install a game.");
            return;
        }

        int rows = 6;
        for (int r = 0; r < rows; r++) {
            int i = v->home_scroll + r;
            if (i >= ns->home_count) break;
            const OvHomeTitle *ht = &ns->home[i];
            int ry = ly + 50 + r * 70;
            bool sel = (i == v->home_sel);

            if (sel) {
                ov_fill_rrect(c, lx + 12, ry, lw - 24, 62, 11.0f, ov_rgb(20, 48, 42));
                ov_stroke_rrect(c, lx + 12, ry, lw - 24, 62, 11.0f, 1.4f, ov_rgba(16, 185, 129, 175));
                ov_fill_rrect(c, lx + 16, ry + 10, 4, 42, 2.0f, C_EMERALD);
            } else {
                ov_fill_rrect(c, lx + 12, ry, lw - 24, 62, 11.0f, ov_rgba(255, 255, 255, 6));
            }

            uint32_t bc = ht->complete ? C_EMERALD : C_AMBER;
            ov_fill_rrect(c, lx + 28, ry + 12, 64, 38, 9.0f, (bc & 0x00FFFFFF) | 0x22000000);
            ov_stroke_rrect(c, lx + 28, ry + 12, 64, 38, 9.0f, 1.1f, (bc & 0x00FFFFFF) | 0x99000000);
            ov_draw_text_center(c, OV_FONT_BOLD, 13.0f, lx + 60, ry + 23, bc, ht->on_nand ? "NAND" : "SD");

            ov_draw_text_ellipsis(c, OV_FONT_BOLD, 17.0f, lx + 106, ry + 9, 680, C_PRI, ht->name);
            char meta[160];
            snprintf(meta, sizeof(meta), "%016llX  •  %s  •  %s",
                     (unsigned long long)ht->app_id,
                     ht->display_version[0] ? ht->display_version : "v0",
                     ht->complete ? "HOME record OK" : "Incomplete — press A to repair");
            ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.5f, lx + 106, ry + 36, 720, ht->complete ? C_SEC : C_AMBER, meta);

            char sz[32];
            ov_format_bytes(ht->bytes, sz, sizeof(sz));
            ov_draw_text_right(c, OV_FONT_BOLD, 16.0f, lx + lw - 24, ry + 19, C_PRI, sz);
        }
    }
}

static void draw_files(OvCanvas *c, const V2State *v) {
    const AppState *st = &v->fs;
    card(c, 28, 76, 604, 64);
    space_line(c, 48, 86, "NAND USER", &st->user_info, false);
    ov_draw_text(c, OV_FONT_REGULAR, 12.5f, 48, 112, C_MUTED, "Safe zone: user:/project_spider/   •   everything else read-only");
    card(c, 648, 76, 604, 64);
    space_line(c, 668, 86, "microSD", &st->sd_info, true);
    ov_draw_text(c, OV_FONT_REGULAR, 12.5f, 668, 112, C_MUTED, "X on SD: copy selected item to user:/project_spider/");

    int lx = 28, ly = 154, lw = 1224, lh = 480;
    card(c, lx, ly, lw, lh);
    bool user = st->active_tab == TAB_USER;
    // storage switcher
    ov_fill_rrect(c, lx + 12, ly + 10, 150, 30, 8.0f, user ? ov_rgba(56, 189, 248, 40) : ov_rgb(30, 41, 59));
    ov_draw_text_center(c, OV_FONT_BOLD, 14.0f, lx + 87, ly + 16, user ? C_CYAN : C_MUTED, "ZL  NAND USER");
    ov_fill_rrect(c, lx + 170, ly + 10, 150, 30, 8.0f, !user ? ov_rgba(167, 139, 250, 40) : ov_rgb(30, 41, 59));
    ov_draw_text_center(c, OV_FONT_BOLD, 14.0f, lx + 245, ly + 16, !user ? C_PURPLE : C_MUTED, "ZR  SD CARD");
    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 15.0f, lx + 340, ly + 16, 700, C_PRI, st->cur_path[st->active_tab]);
    char cnt[40];
    snprintf(cnt, sizeof(cnt), "%d items", st->entry_count);
    ov_draw_text_right(c, OV_FONT_REGULAR, 13.0f, lx + lw - 20, ly + 18, C_MUTED, cnt);

    int rows = 8;
    if (st->entry_count == 0) {
        ov_draw_text_center(c, OV_FONT_REGULAR, 16.0f, lx + lw / 2, ly + 220, C_MUTED, "Empty folder (or storage not mounted)");
    }
    for (int r = 0; r < rows; r++) {
        int i = st->scroll_offset + r;
        if (i >= st->entry_count) break;
        const FileEntry *e = &st->entries[i];
        int ry = ly + 52 + r * 52;
        if (i == st->selected) {
            ov_fill_rrect(c, lx + 8, ry, lw - 16, 46, 9.0f, ov_rgb(22, 43, 69));
            ov_stroke_rrect(c, lx + 8, ry, lw - 16, 46, 9.0f, 1.2f, ov_rgba(56, 189, 248, 150));
        }
        if (e->is_dir) ov_icon_folder(c, lx + 22, ry + 10, 26, e->is_protected ? C_AMBER : C_CYAN);
        else ov_icon_file(c, lx + 24, ry + 9, 26, C_SEC, C_MUTED);
        ov_draw_text_ellipsis(c, e->is_dir ? OV_FONT_BOLD : OV_FONT_REGULAR, 16.0f, lx + 62, ry + 12, 820, e->is_protected ? C_SEC : C_PRI, e->name);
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

// ---------------- footer / modals ----------------
static void footer(OvCanvas *c, const V2State *v) {
    int y = 672;
    ov_fill_rect(c, 0, 656, OV_SCREEN_W, 64, ov_rgb(13, 18, 30));
    int x = 28;
    x = btn(c, x, y, "L/R", "Tabs");
    switch (v->tab) {
    case V2_TAB_USB:
        if (!v->usb_running) x = btn(c, x, y, "X", "Start MTP");
        break;
    case V2_TAB_NUP:
        if (!v->nup.view_home) {
            x = btn(c, x, y, "A", "Install to HOME (NAND)");
            x = btn(c, x, y, "X", "HOME Titles");
            x = btn(c, x, y, "Y", "Rescan");
        } else {
            x = btn(c, x, y, "A", "Repair");
            x = btn(c, x, y, "Y", "Remove");
            x = btn(c, x, y, "X", "NAND .nup");
        }
        x = btn(c, x, y, "ZL", "Sig Plugin");
        break;
    case V2_TAB_LAUNCHER:
        x = btn(c, x, y, "A", "Launch");
        x = btn(c, x, y, "X", "Rescan");
        break;
    case V2_TAB_FORWARDERS:
        x = btn(c, x, y, "A", "Build .nsp");
        x = btn(c, x, y, "Y", "Donor");
        x = btn(c, x, y, "X", "Rescan");
        break;
    case V2_TAB_FILES:
        x = btn(c, x, y, "A", "Open / Info");
        x = btn(c, x, y, "B", "Up");
        x = btn(c, x, y, "ZL/ZR", "Storage");
        x = btn(c, x, y, "X", "Copy to NAND");
        x = btn(c, x, y, "Y", "Delete");
        break;
    default: break;
    }
    btn(c, x, y, "+", "Exit");
}

static void dim(OvCanvas *c) {
    ov_fill_rect(c, 0, 0, OV_SCREEN_W, OV_SCREEN_H, ov_rgba(5, 8, 15, 190));
}

static void modal_progress(OvCanvas *c, const V2State *v) {
    dim(c);
    int w = 760, h = 230, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    ov_draw_text(c, OV_FONT_BOLD, 20.0f, x + 28, y + 20, C_PRI, v->prog_title);
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 15.0f, x + 28, y + 58, w - 56, C_SEC, v->prog_file);
    double frac = v->prog_total ? (double)v->prog_done / (double)v->prog_total : v->prog_pct / 100.0;
    progress_bar(c, x + 28, y + 96, w - 56, 18, frac, C_CYAN);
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
    if (v->prog_total) ov_draw_text_right(c, OV_FONT_REGULAR, 13.0f, x + w - 28, y + 190, C_MUTED, "B: cancel");
}

static void modal_confirm(OvCanvas *c, const V2State *v, bool launch) {
    dim(c);
    int w = 760, h = 250, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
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
    dim(c);
    int w = 860, h = 150 + v->info_count * 28, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    ov_draw_text(c, OV_FONT_BOLD, 20.0f, x + 28, y + 20, v->info_bad ? C_ROSE : C_PRI, v->info_title);
    for (int i = 0; i < v->info_count; i++) {
        ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 15.0f, x + 28, y + 64 + i * 28, w - 56, C_SEC, v->info_lines[i]);
    }
    btn(c, x + 28, y + h - 44, "A / B", "Close");
}

static void modal_confirm_nup(OvCanvas *c, const V2State *v) {
    dim(c);
    int w = 820, h = 290, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    ov_draw_text(c, OV_FONT_BOLD, 20.0f, x + 28, y + 20, C_CYAN, "Install .nup to HOME (System Memory)?");
    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 18.0f, x + 28, y + 58, w - 56, C_PRI, v->pending_nup_name);
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.5f, x + 28, y + 88, w - 56, C_SEC, v->pending_nup_path);

    char sz[32], nd[32], fr[32], line[180];
    ov_format_bytes(v->pending_nup_size, sz, sizeof(sz));
    ov_format_bytes(v->pending_nup_need, nd, sizeof(nd));
    ov_format_bytes(v->fs.user_info.free_bytes, fr, sizeof(fr));
    snprintf(line, sizeof(line), "Dump size: %s   •   Est. HOME size: ~%s   •   NAND free: %s", sz, nd, fr);
    ov_draw_text(c, OV_FONT_BOLD, 14.5f, x + 28, y + 124, C_EMERALD, line);

    ov_draw_text(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 158, C_SEC,
                 "Streams directly from NAND into System Memory (NCM) with saves in NAND — zero large SD copy.");
    ov_draw_text(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 182, C_MUTED,
                 "Source .nup stays untouched until you optionally choose to delete it after install.");
    btn(c, x + 28, y + h - 48, "A", "Install to HOME (NAND)");
    btn(c, x + 290, y + h - 48, "B", "Cancel");
}

static void modal_post_nup(OvCanvas *c, const V2State *v) {
    dim(c);
    int w = 840, h = 270, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    ov_draw_text(c, OV_FONT_BOLD, 21.0f, x + 28, y + 20, C_EMERALD, "Installed to HOME (System Memory)!");
    ov_draw_text_ellipsis(c, OV_FONT_BOLD, 15.5f, x + 28, y + 60, w - 56, C_PRI, v->post_nup_msg);
    if (v->post_nup_need_restart) {
        ov_draw_text(c, OV_FONT_BOLD, 14.5f, x + 28, y + 96, C_AMBER,
                     "seedswap-sig v1.13.0 was deployed to SD:/kaihen/plugins/ — relaunch kaiHEN once before starting the game!");
    } else {
        ov_draw_text(c, OV_FONT_REGULAR, 14.5f, x + 28, y + 96, C_SEC,
                     "You can return to the HOME menu and launch the game directly from System Memory.");
    }
    ov_draw_text_ellipsis(c, OV_FONT_REGULAR, 13.5f, x + 28, y + 138, w - 56, C_MUTED, v->pending_nup_path);
    ov_draw_text(c, OV_FONT_REGULAR, 14.0f, x + 28, y + 162, C_SEC,
                 "Optional: press Y to delete the source .nup from user:/project_spider/ and reclaim NAND space.");
    btn(c, x + 28, y + h - 48, "A / B", "Keep .nup & Close");
    btn(c, x + 270, y + h - 48, "Y", "Delete source .nup");
}

static void modal_confirm_home_remove(OvCanvas *c, const V2State *v) {
    dim(c);
    int w = 780, h = 240, x = (OV_SCREEN_W - w) / 2, y = (OV_SCREEN_H - h) / 2;
    card(c, x, y, w, h);
    ov_draw_text(c, OV_FONT_BOLD, 20.0f, x + 28, y + 20, C_ROSE, "Remove title from HOME?");
    if (v->nup.home_count > 0 && v->home_sel < v->nup.home_count) {
        const OvHomeTitle *ht = &v->nup.home[v->home_sel];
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

void ov_v2_render(uint32_t *fb_pixels, int stride_px, const V2State *v) {
    OvCanvas canvas = { .pixels = fb_pixels, .width = OV_SCREEN_W, .height = OV_SCREEN_H, .stride_px = stride_px };
    OvCanvas *c = &canvas;
    ov_fill_vgrad(c, 0, 0, OV_SCREEN_W, OV_SCREEN_H, C_BG_TOP, C_BG_BOT);
    ov_draw_glow(c, 220.0f, 40.0f, 460.0f, 180.0f, C_CYAN, 0.08f);
    ov_draw_glow(c, 1080.0f, 60.0f, 380.0f, 160.0f, C_EMERALD, 0.05f);
    header(c, v);
    switch (v->tab) {
    case V2_TAB_USB: draw_usb(c, v); break;
    case V2_TAB_NUP: draw_nup(c, v); break;
    case V2_TAB_LAUNCHER: draw_launcher(c, v); break;
    case V2_TAB_FORWARDERS: draw_forwarders(c, v); break;
    case V2_TAB_FILES: draw_files(c, v); break;
    default: break;
    }
    footer(c, v);

    switch (v->modal) {
    case V2_MODAL_PROGRESS: modal_progress(c, v); break;
    case V2_MODAL_CONFIRM_DELETE: modal_confirm(c, v, false); break;
    case V2_MODAL_CONFIRM_LAUNCH: modal_confirm(c, v, true); break;
    case V2_MODAL_CONFIRM_NUP_INSTALL: modal_confirm_nup(c, v); break;
    case V2_MODAL_POST_NUP_INSTALL: modal_post_nup(c, v); break;
    case V2_MODAL_CONFIRM_HOME_REMOVE: modal_confirm_home_remove(c, v); break;
    case V2_MODAL_INFO: modal_info(c, v); break;
    default: break;
    }

    if (v->toast.frames_left > 0 && v->toast.text[0]) {
        int tw = ov_text_width(OV_FONT_BOLD, 14.5f, v->toast.text) + 42;
        if (tw > 1100) tw = 1100;
        int tx = (OV_SCREEN_W - tw) / 2;
        int ty = 612;
        ov_fill_rrect(c, tx, ty, tw, 38, 19.0f, ov_rgb(17, 24, 39));
        ov_stroke_rrect(c, tx, ty, tw, 38, 19.0f, 1.5f, v->toast.accent_color);
        ov_draw_text_center(c, OV_FONT_BOLD, 14.5f, OV_SCREEN_W / 2, ty + 10, C_PRI, v->toast.text);
    }
}
