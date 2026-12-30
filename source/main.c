#include "ov_fs.h"
#include "ov_keyscan.h"
#include "ov_gfx.h"
#include "ov_mtp.h"
#include "ov_safety.h"
#include "ov_protect.h"
#include "ov_ui.h"
#include "ov_v2.h"
#include "ov_icons.h"
#include "ov_modinst.h"
#include "ov_touch.h"
#include "ov_audio.h"
#include "ov_extras.h"
#include <switch.h>
#include <stdarg.h>
#include <stdio.h>
#include <strings.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

extern void ov_ss_set_pad(PadState *pad);
static u64 touch_progress_buttons(void);

static Framebuffer *g_fb;
static PadState    *g_pad;
static V2State     *g_v;

static void show_toast(V2State *v, const char *msg, uint32_t accent) {
    snprintf(v->toast.text, sizeof(v->toast.text), "%s", msg);
    v->toast.accent_color = accent;
    v->toast.frames_left = 200;
}

// [-] cycles the UI theme from anywhere (tabs, modals, progress pumps) and saves it to SD.
static bool theme_hotkey(u64 kdown) {
    if (!(kdown & HidNpadButton_Minus)) return false;
    int next = (ov_theme_get() + 1) % ov_theme_count();
    ov_theme_set(next);
    if (g_v) g_v->theme_sel = next;
    ov_ui_settings_save();
    return true;
}

/* R3 (right stick click) is unused on every tab, so it toggles menu music. */
static void music_hotkey(u64 kdown) {
    if (kdown & HidNpadButton_StickR) ov_audio_toggle_mute();
}


static void render_frame(void) {
    u32 stride_bytes = 0;
    uint32_t *pixels = (uint32_t *)framebufferBegin(g_fb, &stride_bytes);
    if (!pixels) return;
    ov_v2_render(pixels, (int)(stride_bytes / 4), g_v);
    framebufferEnd(g_fb);
}

static void info_reset(V2State *v, const char *title, bool bad) {
    snprintf(v->info_title, sizeof(v->info_title), "%s", title);
    v->info_count = 0;
    v->info_bad = bad;
}

static void info_add(V2State *v, const char *fmt, ...) {
    if (v->info_count >= 8) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(v->info_lines[v->info_count++], sizeof(v->info_lines[0]), fmt, ap);
    va_end(ap);
}

static int build_known_titles(const V2State *v, OvSaveKnownTitle *out, int cap) {
    int n = v->nup.home_count < cap ? v->nup.home_count : cap;
    for (int i = 0; i < n; i++) {
        out[i].app_id = v->nup.home[i].app_id;
        out[i].name   = v->nup.home[i].name;
    }
    return n;
}

static void saves_open_for_home(V2State *v, uint64_t app_id, const char *name) {
    OvSaveKnownTitle known[256];
    int n = build_known_titles(v, known, 256);
    ov_saves_scan_title(&v->saves, app_id, name, known, n);
}

static void saves_run_everywhere_scan(V2State *v) {
    OvSaveKnownTitle known[256];
    int n = build_known_titles(v, known, 256);
    ov_saves_scan_everywhere(&v->saves, known, n);
}

static void clamp_list(int count, int *sel, int *scroll, int rows) {
    if (count <= 0) { *sel = 0; *scroll = 0; return; }
    if (*sel < 0) *sel = 0;
    if (*sel >= count) *sel = count - 1;
    if (*sel < *scroll) *scroll = *sel;
    else if (*sel >= *scroll + rows) *scroll = *sel - rows + 1;
    int ms = count - rows;
    if (ms < 0) ms = 0;
    if (*scroll > ms) *scroll = ms;
    if (*scroll < 0) *scroll = 0;
}

static void files_list(V2State *v) {
    ov_fs_list_dir(&v->fs);
}

static void refresh_all(V2State *v) {
    ov_fs_refresh_space(&v->fs);
    files_list(v);
}

// ---------- USB ----------
static void usb_start(V2State *v) {
    if (v->usb_running) return;
    if (!v->fs.user_info.mounted && !v->fs.sd_info.mounted) {
        v->usb_failed = true;
        return;
    }
    v->usb_running = ov_mtp_start(&v->fs);
    v->usb_failed = !v->usb_running;
}

static void usb_stop(V2State *v) {
    if (!v->usb_running) return;
    ov_mtp_stop(&v->fs);
    v->usb_running = false;
    ov_fs_refresh_space(&v->fs);
    files_list(v);
}

static bool usb_is_active_transfer(const V2State *v) {
    return v->usb_running && (ov_mtp_is_busy() || ov_mtp_is_stream_busy() || v->fs.mtp.transferring || v->fs.mtp.stream_finalizing);
}

static bool usb_busy_guard(V2State *v) {
    if (usb_is_active_transfer(v)) {
        show_toast(v, "USB transfer / stream in progress — wait for it to finish", ov_rgb(0xD9, 0xB4, 0x5A));
        return true;
    }
    return false;
}

static int count_log_lines(void) {
    const char *s = ov_nup_get_log();
    int n = 0;
    for (const char *p = s; p && *p;) {
        n++;
        const char *nl = strchr(p, '\n');
        if (!nl) break;
        p = nl + 1;
    }
    return n;
}

static void open_incomplete_view(V2State *v) {
    v->tab = V2_TAB_NUP;
    if (!usb_is_active_transfer(v)) {
        ov_nup_scan(&v->nup, v->fs.user_info.mounted);
    }
    v->nup.view_mode = OV_NUP_VIEW_INCOMPLETE;
    clamp_list(v->nup.incomplete_count, &v->inc_sel, &v->inc_scroll, 5);
}

static int find_incomplete_home_idx(const OvNupState *ns, int inc_pos) {
    int k = 0;
    for (int i = 0; i < ns->home_count; i++) {
        if (!ns->home[i].complete) {
            if (k == inc_pos) return i;
            k++;
        }
    }
    return -1;
}

// Load at most ONE visible (or near-visible) uncached icon per frame, strictly OUTSIDE render_frame()
static void pump_visible_icons(const V2State *v) {
    if (v->tab != V2_TAB_NUP || v->modal != V2_MODAL_NONE) return;
    if (usb_is_active_transfer(v)) return;
    const OvNupState *ns = &v->nup;
    if (ns->view_mode == OV_NUP_VIEW_DUMPS && ns->count > 0) {
        int start = v->nup_scroll > 1 ? v->nup_scroll - 1 : 0;
        int end = v->nup_scroll + 8;
        if (end > ns->count) end = ns->count;
        for (int i = start; i < end; i++) {
            if (!ov_icons_has_dump(ns->items[i].path)) {
                ov_icons_load_dump(ns->items[i].path, ns->keys_path);
                return;
            }
        }
    } else if (ns->view_mode == OV_NUP_VIEW_HOME && ns->home_count > 0) {
        int start = v->home_scroll > 1 ? v->home_scroll - 1 : 0;
        int end = v->home_scroll + 8;
        if (end > ns->home_count) end = ns->home_count;
        for (int i = start; i < end; i++) {
            if (!ov_icons_has_home(ns->home[i].app_id)) {
                ov_icons_load_home(ns->home[i].app_id);
                return;
            }
        }
    }
}


static void modinst_rescan(V2State *v) {
    OvModHomeTitle *home = NULL;
    int n = v->nup.home_count;
    if (n > 0) {
        home = (OvModHomeTitle *)calloc((size_t)n, sizeof(OvModHomeTitle));
        if (home) {
            for (int i = 0; i < n; i++) {
                home[i].tid = v->nup.home[i].app_id;
                snprintf(home[i].name, sizeof(home[i].name), "%.127s", v->nup.home[i].name);
            }
        } else n = 0;
    }
    ov_modinst_scan(&v->modinst, home, n);
    free(home);
    clamp_list(v->modinst.count, &v->modinst.sel, &v->modinst.scroll, 7);
}

static void mod_lookup_name(V2State *v, const char *tid_hex) {
    v->mod_target_name[0] = 0;
    uint64_t tid = strtoull(tid_hex, NULL, 16);
    for (int i = 0; i < v->nup.home_count; i++) {
        if (v->nup.home[i].app_id == tid) {
            snprintf(v->mod_target_name, sizeof(v->mod_target_name), "%.127s", v->nup.home[i].name);
            return;
        }
    }
    snprintf(v->mod_target_name, sizeof(v->mod_target_name), "Title not found on HOME");
}

static void mod_open_picker(V2State *v) {
    v->mod_pick_sel = 0;
    v->mod_pick_scroll = 0;
    uint64_t tid = strtoull(v->mod_target_tid, NULL, 16);
    for (int i = 0; i < v->nup.home_count && tid; i++) {
        if (v->nup.home[i].app_id == tid) { v->mod_pick_sel = i; break; }
    }
    clamp_list(v->nup.home_count, &v->mod_pick_sel, &v->mod_pick_scroll, 7);
    v->modal = V2_MODAL_MOD_PICK;
}

typedef struct {
    uint64_t start;
    uint64_t last_render;
    uint64_t speed_tick;   // start of current speed window
    uint64_t speed_done;   // bytes done at start of current speed window
    bool rendered;
} ModProgCtx;

static bool mod_progress_cb(void *ctx, uint64_t done, uint64_t total, int files_done, int files_total, const char *cur) {
    ModProgCtx *p = (ModProgCtx *)ctx;
    V2State *v = g_v;
    padUpdate(g_pad);
    v->prog_done = done;
    v->prog_total = total;
    uint64_t now = armGetSystemTick();
    // Redraw (software 1280x720 raster + VSync) at most every 250 ms; the first call always draws.
    // Cancel (B / touch) is still polled on every callback (~150 ms).
    bool do_render = !p->rendered || armTicksToNs(now - p->last_render) >= 250000000ULL || (total && done >= total);
    if (do_render) {
        uint64_t win = armTicksToNs(now - p->speed_tick);
        if (p->rendered && win >= 200000000ULL && done >= p->speed_done) {
            // Live speed over the recent window, so the readout tracks the real current rate.
            v->prog_speed = ((double)(done - p->speed_done) / (1024.0 * 1024.0)) / ((double)win / 1e9);
            p->speed_tick = now;
            p->speed_done = done;
        } else if (!p->rendered) {
            uint64_t ns = armTicksToNs(now - p->start);
            if (ns > 1000000ULL) v->prog_speed = ((double)done / (1024.0 * 1024.0)) / ((double)ns / 1e9);
            p->speed_tick = now;
            p->speed_done = done;
        }
    }
    char stage[160];
    snprintf(stage, sizeof(stage), "Files: %d / %d", files_done, files_total);
    snprintf(v->prog_stage, sizeof(v->prog_stage), "%s", stage);
    if (cur) snprintf(v->prog_file, sizeof(v->prog_file), "%.255s", cur);
    if (do_render) {
        render_frame();
        p->last_render = armGetSystemTick();
        p->rendered = true;
    }
    u64 pk = padGetButtonsDown(g_pad) | touch_progress_buttons();
    theme_hotkey(pk);
    music_hotkey(pk);
    if (pk & HidNpadButton_B) { v->prog_cancel = true; return false; }
    return appletMainLoop();
}

static void mod_do_install(V2State *v) {
    if (v->modinst.sel < 0 || v->modinst.sel >= v->modinst.count) { v->modal = V2_MODAL_NONE; return; }
    OvStagedMod m = v->modinst.items[v->modinst.sel];
    v->prog_done = 0;
    v->prog_total = m.unpacked;
    v->prog_pct = 0;
    v->prog_speed = 0;
    v->prog_cancel = false;
    v->prog_cancellable = true;
    snprintf(v->prog_title, sizeof(v->prog_title), "Installing LayeredFS Mod");
    snprintf(v->prog_file, sizeof(v->prog_file), "%.255s", m.name);
    snprintf(v->prog_stage, sizeof(v->prog_stage), "Preparing...");
    v->modal = V2_MODAL_PROGRESS;
    render_frame();

    ov_fs_refresh_space(&v->fs);
    ModProgCtx pc = { armGetSystemTick(), 0, 0, 0, false };
    char msg[300] = "";
    bool ok = ov_modinst_install(&m, v->mod_target_tid, v->fs.sd_info.free_bytes, v->fs.sd_info.mounted,
                                 mod_progress_cb, &pc, msg, sizeof(msg));
    v->prog_cancellable = false;
    ov_fs_refresh_space(&v->fs);
    ov_kaihen_scan(&v->kaihen, &v->nup);
    if (ok) {
        v->mod_last_installed = m;
        struct stat sb;
        v->mod_last_source_exists = (stat(m.path, &sb) == 0);
        snprintf(v->mod_result_msg, sizeof(v->mod_result_msg), "%.299s", msg);
        v->modal = V2_MODAL_MOD_POST;
    } else {
        v->modal = V2_MODAL_NONE;
        info_reset(v, "Mod install failed", true);
        info_add(v, "%.175s", msg);
        v->modal = V2_MODAL_INFO;
    }
}

static void switch_tab(V2State *v, int dir) {
    V2Tab old = v->tab;
    if (old == V2_TAB_FILES) v->files_move_active = false; // leaving Files drops a pending move
    v->tab = (V2Tab)(((int)v->tab + dir + V2_TAB_COUNT) % V2_TAB_COUNT);
    bool busy = usb_is_active_transfer(v);
    if (v->tab == V2_TAB_NUP) {
        if (!busy) ov_nup_scan(&v->nup, v->fs.user_info.mounted);
        clamp_list(v->nup.count, &v->nup_sel, &v->nup_scroll, 6);
        clamp_list(v->nup.home_count, &v->home_sel, &v->home_scroll, 6);
        clamp_list(v->nup.incomplete_count, &v->inc_sel, &v->inc_scroll, 5);
    }
    if (v->tab == V2_TAB_LOG) {
        int nl = count_log_lines();
        v->log_scroll = nl > 19 ? nl - 19 : 0;
    }
    if (v->tab == V2_TAB_LAUNCHER && !busy) ov_apps_scan(&v->apps, v->fs.user_info.mounted);
    if (v->tab == V2_TAB_FORWARDERS) {
        if (!v->fwd.scanned && !busy) ov_fwd_scan(&v->fwd);
        clamp_list(v->fwd.count, &v->fwd_sel, &v->fwd_scroll, 7);
    }
    if (v->tab == V2_TAB_KAIHEN && !busy) {
        if (!v->kaihen.scanned) ov_kaihen_scan(&v->kaihen, &v->nup);
        if (!v->modinst.scanned) modinst_rescan(v);
    }
    if (v->tab == V2_TAB_FILES && !busy) refresh_all(v);
    if (v->tab == V2_TAB_THEMES) {
        v->theme_sel = ov_theme_get();
        v->layout_sel = (int)ov_layout_get();
        v->bgm_sel = ov_audio_get_track();
    }
    if (!busy) ov_fs_refresh_space(&v->fs);
}


static void fwd_pump(void *ctx, int pct, const char *stage) {
    (void)ctx;
    V2State *v = g_v;
    padUpdate(g_pad);
    v->prog_pct = pct;
    v->prog_done = (uint64_t)pct;
    v->prog_total = 100;
    if (stage) snprintf(v->prog_stage, sizeof(v->prog_stage), "%.159s", stage);
    render_frame();
    theme_hotkey(padGetButtonsDown(g_pad));
    music_hotkey(padGetButtonsDown(g_pad));
}

static void refresh_live_keys(V2State *v, bool force) {
    if (ov_nup_refresh_keys(&v->nup, force)) ov_icons_invalidate_all();
}

static void prepare_fwd_confirm(V2State *v, const OvFwdApp *app) {
    if (!app) return;
    refresh_live_keys(v, false);
    OvFwdApp app_copy = *app; // Copy first! app may point into v->fwd.apps[]
    if (!v->fwd.scanned || v->fwd.donor_count == 0) ov_fwd_rescan_donors(&v->fwd);
    v->pending_fwd_app = app_copy;
    v->pending_fwd_salt = 0;
    const OvDonor *dn = (v->fwd.donor_count > 0 && v->fwd.donor_sel >= 0 && v->fwd.donor_sel < v->fwd.donor_count)
                            ? &v->fwd.donors[v->fwd.donor_sel] : NULL;
    memset(&v->pending_fwd_opts, 0, sizeof(v->pending_fwd_opts));
    v->pending_fwd_opts.title_id = ov_fwd_compute_tid(dn, app_copy.sd_path, 0);
    v->pending_fwd_opts.no_user_select = true;
    v->pending_fwd_opts.return_to_menu = false;
    v->pending_fwd_opts.install_to_home = (dn && dn->sw2 && dn->has_codeinfo && v->nup.keys_present);
    v->modal = V2_MODAL_CONFIRM_FWD_INSTALL;
}

static void do_fwd_install(V2State *v) {
    refresh_live_keys(v, false);
    const OvDonor *dn = (v->fwd.donor_count > 0 && v->fwd.donor_sel >= 0 && v->fwd.donor_sel < v->fwd.donor_count)
                            ? &v->fwd.donors[v->fwd.donor_sel] : NULL;
    v->pending_fwd_opts.install_to_home = (dn && dn->sw2 && dn->has_codeinfo && v->nup.keys_present);

    v->prog_done = 0;
    v->prog_total = 100;
    v->prog_pct = 0;
    v->prog_speed = 0;
    v->prog_cancel = false;
    v->prog_cancellable = false;
    snprintf(v->prog_title, sizeof(v->prog_title), "%s",
             v->pending_fwd_opts.install_to_home ? "Installing .nro Forwarder to HOME" : "Building Switch 2 Forwarder .nsp");
    snprintf(v->prog_file, sizeof(v->prog_file), "%.255s", v->pending_fwd_app.title);
    snprintf(v->prog_stage, sizeof(v->prog_stage), "Packaging ounce-hbloader + donor main.npdm...");
    v->modal = V2_MODAL_PROGRESS;
    render_frame();

    bool need_restart = false;
    uint64_t out_tid = 0;
    char out_nsp[512] = "";
    char out_msg[380] = "";
    bool ok = ov_fwd_build_and_install(&v->fwd, &v->pending_fwd_app, &v->pending_fwd_opts,
                                       v->nup.keys_present ? v->nup.keys_path : NULL,
                                       fwd_pump, NULL, &need_restart, &out_tid,
                                       out_nsp, sizeof(out_nsp), out_msg, sizeof(out_msg));
    v->modal = V2_MODAL_NONE;
    v->fwd_last_ok = ok;
    snprintf(v->fwd_last, sizeof(v->fwd_last), "%.255s", out_msg);

    if (ok) {
        v->fwd.built_count++;
        if (v->pending_fwd_opts.install_to_home) {
            ov_fs_refresh_space(&v->fs);
            ov_nup_scan(&v->nup, v->fs.user_info.mounted);
        }
        info_reset(v, v->pending_fwd_opts.install_to_home ? "Forwarder Installed to HOME!" : "Forwarder .nsp Built", false);
        info_add(v, "App: %.120s", v->pending_fwd_app.title);
        info_add(v, "Title ID: %016llX  •  Target: sdmc:%s", (unsigned long long)out_tid, v->pending_fwd_app.sd_path);
        info_add(v, "Package: %.165s", out_nsp);
        if (v->pending_fwd_opts.install_to_home) {
            if (need_restart) {
                info_add(v, "Note: seedswap-sig plugin was deployed — relaunch kaiHEN once before launching.");
            } else {
                info_add(v, "Return to HOME and launch directly! Manage/remove anytime in NAND Games -> HOME Titles.");
            }
        } else {
            info_add(v, "Place console prod.keys at SD:/switch/prod.keys to install directly to HOME.");
        }
        v->modal = V2_MODAL_INFO;
    } else {
        info_reset(v, "Forwarder Failed", true);
        info_add(v, "%.175s", out_msg[0] ? out_msg : "Check Log tab for details.");
        v->modal = V2_MODAL_INFO;
    }
}

// ---------- progress pumps ----------
typedef struct { uint64_t start; } PumpT;

static bool copy_pump(void *ctx, uint64_t done, uint64_t total) {
    PumpT *p = (PumpT *)ctx;
    V2State *v = g_v;
    padUpdate(g_pad);
    v->prog_done = done;
    v->prog_total = total;
    uint64_t ns = armTicksToNs(armGetSystemTick() - p->start);
    if (ns > 1000000ULL) v->prog_speed = ((double)done / (1024.0 * 1024.0)) / ((double)ns / 1e9);
    render_frame();
    u64 pk = padGetButtonsDown(g_pad) | touch_progress_buttons();
    theme_hotkey(pk);
    music_hotkey(pk);
    if (pk & HidNpadButton_B) { v->prog_cancel = true; return false; }
    return appletMainLoop();
}

static bool files_copy_pump(void *ctx) {
    (void)ctx;
    V2State *v = g_v;
    padUpdate(g_pad);
    snprintf(v->prog_title, sizeof(v->prog_title), "%.95s", v->fs.progress.title);
    snprintf(v->prog_file, sizeof(v->prog_file), "%s", v->fs.progress.current_file);
    v->prog_done = v->fs.progress.bytes_done;
    v->prog_total = v->fs.progress.bytes_total;
    v->prog_speed = v->fs.progress.speed_mbps;
    v->prog_stage[0] = 0;
    render_frame();
    u64 pk = padGetButtonsDown(g_pad) | touch_progress_buttons();
    theme_hotkey(pk);
    music_hotkey(pk);
    if (pk & HidNpadButton_B) return false;
    return appletMainLoop();
}

// ---------- actions ----------
static uint64_t g_arcade_last_tick = 0;

// ---------------- Per-game Extras Finder (Games -> HOME) ----------------
#define OV_EXTRAS_ROWS 6

static void prepare_nup_confirm_from_item(V2State *v, const OvNupItem *it);
static int extras_visible_count(const V2State *v) {
    if (v->extras_filter <= 0) return v->extras.count;
    int k = v->extras_filter - 1;
    return (k < OV_EXTRA_KIND_COUNT) ? v->extras.counts[k] : 0;
}

// Map a filtered-view index to the index in extras.items (-1 if out of range).
static int extras_item_index(const V2State *v, int vis) {
    if (vis < 0) return -1;
    int n = 0;
    for (int i = 0; i < v->extras.count; i++) {
        if (v->extras_filter > 0 && (int)v->extras.items[i].kind != v->extras_filter - 1) continue;
        if (n == vis) return i;
        n++;
    }
    return -1;
}

static void extras_clamp(V2State *v) {
    clamp_list(extras_visible_count(v), &v->extras_sel, &v->extras_scroll, OV_EXTRAS_ROWS);
}

static void extras_scan_current(V2State *v) {
    int idx = v->extras_home_idx;
    if (idx < 0 || idx >= v->nup.home_count) return;
    const OvHomeTitle *ht = &v->nup.home[idx];
    ov_extras_scan(&v->extras, ht->app_id, ht->name, v->fs.user_info.mounted);
    extras_clamp(v);
}

static void extras_open_for_home(V2State *v) {
    v->extras_home_idx = v->home_sel;
    v->extras_filter = 0;
    v->extras_sel = 0;
    v->extras_scroll = 0;
    v->extras_info = false;
    v->extras_return = false;
    v->prog_done = 0; v->prog_total = 100; v->prog_pct = 40;
    v->prog_cancel = false; v->prog_cancellable = false;
    snprintf(v->prog_title, sizeof(v->prog_title), "Extras Finder");
    snprintf(v->prog_file, sizeof(v->prog_file), "%.127s", v->nup.home[v->home_sel].name);
    snprintf(v->prog_stage, sizeof(v->prog_stage), "Scanning SD card + NAND user:/project_spider for updates, DLC, mods, saves, covers...");
    v->modal = V2_MODAL_PROGRESS;
    render_frame();
    extras_scan_current(v);
    v->modal = V2_MODAL_EXTRAS;
    char msg[160];
    snprintf(msg, sizeof(msg), "Extras: %d update(s), %d DLC, %d mod(s), %d save(s), %d cover(s)",
             v->extras.counts[OV_EXTRA_UPDATE], v->extras.counts[OV_EXTRA_DLC], v->extras.counts[OV_EXTRA_MOD],
             v->extras.counts[OV_EXTRA_SAVE], v->extras.counts[OV_EXTRA_COVER]);
    show_toast(v, msg, ov_rgb(0x6F, 0xA8, 0x9B));
}

// Build the install confirmation for a local update / DLC found by the finder,
// reusing the scanned dump entry when the Games list already knows this file.
static void extras_prepare_install(V2State *v, const OvExtraItem *it) {
    for (int i = 0; i < v->nup.count; i++) {
        char disp[512];
        ov_nup_display_path(v->nup.items[i].path, disp, sizeof(disp));
        if (strcasecmp(disp, it->path) == 0 || strcasecmp(v->nup.items[i].path, it->path) == 0) {
            prepare_nup_confirm_from_item(v, &v->nup.items[i]);
            v->extras_return = true;
            return;
        }
    }
    OvNupItem tmp;
    memset(&tmp, 0, sizeof(tmp));
    snprintf(tmp.path, sizeof(tmp.path), "%s", it->path);
    snprintf(tmp.name, sizeof(tmp.name), "%.127s", it->name);
    tmp.title_id = it->tid;
    tmp.size = it->size;
    tmp.format = ov_nup_format_from_name(it->name);
    tmp.needs_keys = (tmp.format != OV_DUMP_NUP);
    tmp.on_sd = ov_nup_path_is_sd(it->path);
    tmp.valid = true;
    prepare_nup_confirm_from_item(v, &tmp);
    v->extras_return = true;
}

static void extras_open_cover(V2State *v, const OvExtraItem *it) {
    int idx = v->extras_home_idx;
    if (idx < 0 || idx >= v->nup.home_count) return;
    const OvHomeTitle *ht = &v->nup.home[idx];
    refresh_live_keys(v, false);
    ov_cover_scan(&v->cover, ht->app_id, ht->name, v->fs.user_info.mounted);
    int found = -1;
    for (int i = 0; i < v->cover.count; i++) {
        if (strcasecmp(v->cover.items[i].name, it->name) == 0) { found = i; break; }
    }
    if (found < 0 && v->cover.count < OV_COVER_MAX_ITEMS) {
        // e.g. sdmc:/covers/ is not part of the cover picker's own scan: add it so it can be applied.
        OvCoverFile *cf = &v->cover.items[v->cover.count];
        char extra_name[160], extra_path[OV_EXTRAS_PATH_MAX];
        snprintf(extra_name, sizeof(extra_name), "%s", it->name);
        snprintf(extra_path, sizeof(extra_path), "%s", it->path);
        memset(cf, 0, sizeof(*cf));
        snprintf(cf->name, sizeof(cf->name), "%.127s", extra_name);
        bool sd = strncasecmp(it->path, "sdmc:", 5) == 0;
        if (sd) snprintf(cf->path, sizeof(cf->path), "%.383s", extra_path + 5);
        else snprintf(cf->path, sizeof(cf->path), "%.383s", extra_path);
        cf->from_sd = sd;
        cf->size = it->size;
        found = v->cover.count++;
    }
    if (found >= 0) {
        v->cover.sel = found;
        clamp_list(v->cover.count, &v->cover.sel, &v->cover.scroll, 6);
    }
    v->extras_return = true;
    v->modal = V2_MODAL_COVER;
}

static void extras_activate(V2State *v) {
    int ii = extras_item_index(v, v->extras_sel);
    if (ii < 0) return;
    OvExtraItem *it = &v->extras.items[ii];
    char msg[240];
    switch (it->kind) {
    case OV_EXTRA_UPDATE:
    case OV_EXTRA_DLC:
        if (usb_busy_guard(v)) return;
        extras_prepare_install(v, it);
        break;
    case OV_EXTRA_MOD:
        if (!it->can_toggle) {
            v->extras_info = true;
            break;
        }
        if (usb_busy_guard(v)) return;
        {
            bool ok = ov_extras_toggle_mod(it, msg, sizeof(msg));
            if (ok) {
                // Refresh so enabled / .disabled state and ordering are current.
                int keep_filter = v->extras_filter, keep_sel = v->extras_sel, keep_scroll = v->extras_scroll;
                extras_scan_current(v);
                v->extras_filter = keep_filter;
                v->extras_sel = keep_sel;
                v->extras_scroll = keep_scroll;
                extras_clamp(v);
            }
            show_toast(v, msg, ok ? ov_rgb(0x7A, 0xC2, 0x83) : ov_rgb(0xD9, 0x6B, 0x6B));
        }
        break;
    case OV_EXTRA_SAVE:
        if (usb_busy_guard(v)) return;
        if (v->extras_home_idx >= 0 && v->extras_home_idx < v->nup.home_count) {
            const OvHomeTitle *ht = &v->nup.home[v->extras_home_idx];
            saves_open_for_home(v, ht->app_id, ht->name);
            v->extras_return = true;
            v->modal = V2_MODAL_SAVES;
        }
        break;
    case OV_EXTRA_COVER:
        if (usb_busy_guard(v)) return;
        extras_open_cover(v, it);
        break;
    default:
        break;
    }
}

static void extras_modal_input(V2State *v, u64 kdown) {
    if (v->extras_info) {
        if (kdown & (HidNpadButton_A | HidNpadButton_B | HidNpadButton_X)) v->extras_info = false;
        return;
    }
    if (kdown & HidNpadButton_B) {
        v->modal = V2_MODAL_NONE;
        v->extras_return = false;
        return;
    }
    if (kdown & (HidNpadButton_Left | HidNpadButton_StickLLeft | HidNpadButton_ZL)) {
        v->extras_filter = (v->extras_filter + 5) % 6;
        v->extras_sel = v->extras_scroll = 0;
    } else if (kdown & (HidNpadButton_Right | HidNpadButton_StickLRight | HidNpadButton_ZR)) {
        v->extras_filter = (v->extras_filter + 1) % 6;
        v->extras_sel = v->extras_scroll = 0;
    } else if (kdown & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
        int n = extras_visible_count(v);
        if (n > 0) v->extras_sel = (v->extras_sel + n - 1) % n;
    } else if (kdown & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
        int n = extras_visible_count(v);
        if (n > 0) v->extras_sel = (v->extras_sel + 1) % n;
    } else if (kdown & HidNpadButton_Y) {
        extras_scan_current(v);
        show_toast(v, "Extras Finder: rescanned SD + NAND", ov_rgb(0x6F, 0xA8, 0x9B));
    } else if (kdown & HidNpadButton_X) {
        if (extras_item_index(v, v->extras_sel) >= 0) v->extras_info = true;
    } else if (kdown & HidNpadButton_A) {
        extras_activate(v);
    }
    extras_clamp(v);
}

static bool     g_arcade_prev_touch = false;
static int      g_arcade_last_tx = 0, g_arcade_last_ty = 0;

static void arcade_update_progress(V2State *v) {
    OvArcadeProgress *p = &v->arcade_prog;
    memset(p, 0, sizeof(*p));
    if (v->modal == V2_MODAL_PROGRESS) {
        p->active = true;
        p->frac = v->prog_total ? (float)((double)v->prog_done / (double)v->prog_total) : (v->prog_pct / 100.0f);
        p->speed_mbps = v->prog_speed;
        snprintf(p->title, sizeof(p->title), "%.127s", v->prog_file[0] ? v->prog_file : v->prog_title);
        snprintf(p->stage, sizeof(p->stage), "%.159s", v->prog_stage);
        return;
    }
    if (v->arcade_install_done) {
        p->complete = true;
        snprintf(p->title, sizeof(p->title), "%.127s", v->arcade_install_title);
        return;
    }
    if (v->usb_running) {
        const OvMtpState *m = &v->fs.mtp;
        if (m->transferring || m->stream_finalizing) {
            p->active = true;
            p->finalizing = m->stream_finalizing;
            p->error = m->has_error;
            p->frac = m->file_bytes_total ? (float)((double)m->file_bytes_done / (double)m->file_bytes_total) : 1.0f;
            p->speed_mbps = m->speed_mbps;
            snprintf(p->title, sizeof(p->title), "%.127s", m->current_file[0] ? m->current_file : m->op_label);
            snprintf(p->stage, sizeof(p->stage), "%.159s", m->status_text);
        } else if (m->stream_done_ok) {
            p->complete = true;
            snprintf(p->title, sizeof(p->title), "%.127s", m->current_file[0] ? m->current_file : m->status_text);
        }
    }
}

static void arcade_open_overlay(V2State *v) {
    v->arcade_open = true;
    v->arcade_install_done = false;
    v->arcade_install_title[0] = 0;
    g_arcade_last_tick = armGetSystemTick();
    g_arcade_prev_touch = false;
    ov_touch_reset();
    arcade_update_progress(v);
}

static bool arcade_poll_and_step(V2State *v, PadState *pad, u64 kdown, u64 kheld);

static uint64_t g_nup_last_render = 0;

static bool nup_progress_pump(void *ctx, float frac, const char *stage) {
    (void)ctx;
    V2State *v = g_v;
    uint64_t now = armGetSystemTick();
    if (frac >= 0.0f) {
        int pct = (int)(frac * 100.0f + 0.5f);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        v->prog_pct = pct;
    }
    if (stage && stage[0]) snprintf(v->prog_stage, sizeof(v->prog_stage), "%.159s", stage);
    uint64_t min_ns = v->arcade_open ? 16666666ULL : 50000000ULL;
    if (armTicksToNs(now - g_nup_last_render) >= min_ns || frac >= 0.99f) {
        g_nup_last_render = now;
        padUpdate(g_pad);
        u64 kdown = padGetButtonsDown(g_pad);
        u64 kheld = padGetButtons(g_pad);
        if (v->arcade_open) {
            arcade_update_progress(v);
            theme_hotkey(kdown);
            music_hotkey(kdown);
            if (!arcade_poll_and_step(v, g_pad, kdown, kheld)) {
                v->arcade_open = false;
                ov_touch_reset();
            }
            render_frame();
        } else {
            render_frame();
            u64 pk = kdown | touch_progress_buttons();
            theme_hotkey(pk);
            music_hotkey(pk);
            if (pk & HidNpadButton_Y) {
                arcade_open_overlay(v);
                render_frame();
            } else if (pk & HidNpadButton_B) {
                v->prog_cancel = true;
                return false;
            }
        }
    }
    return appletMainLoop();
}

static int count_queued_dumps(const OvNupState *ns) {
    int q = 0;
    for (int i = 0; i < ns->count; i++) if (ns->items[i].queued) q++;
    return q;
}

static void prepare_nup_confirm_from_item(V2State *v, const OvNupItem *it) {
    refresh_live_keys(v, false);
    v->pending_is_queue = false;
    v->pending_queue_count = 0;
    v->pending_auto_delete = false;
    ov_nup_display_path(it->path, v->pending_nup_path, sizeof(v->pending_nup_path));
    snprintf(v->pending_nup_name, sizeof(v->pending_nup_name), "%.127s", it->name);
    v->pending_nup_tid = it->title_id;
    v->pending_nup_size = it->size;
    v->pending_nup_need = it->est_nand_bytes ? it->est_nand_bytes : it->size;
    v->pending_nup_fmt = it->format;
    v->pending_nup_addons = it->addons;
    v->pending_nup_keys_missing = it->keys_missing;
    ov_nup_preflight_target(&v->nup, it->path, v->install_to_sd, &v->pending_pf);
    v->modal = V2_MODAL_CONFIRM_NUP_INSTALL;
}

static void prepare_nup_queue_confirm(V2State *v) {
    refresh_live_keys(v, false);
    v->pending_is_queue = true;
    v->pending_auto_delete = false;
    v->pending_queue_count = 0;
    v->pending_queue_need = 0;
    v->pending_queue_size = 0;
    memset(&v->pending_pf, 0, sizeof(v->pending_pf));
    v->pending_pf.headroom_bytes = OV_SPACE_HEADROOM;
    uint64_t q_free = 0;
    bool q_ready = ov_nup_home_free_for(v->install_to_sd, &q_free);
    if (!v->install_to_sd && !q_ready) { q_ready = v->nup.nand_home_ready; q_free = v->nup.nand_home_free; }
    v->pending_pf.free_bytes = q_free;
    v->pending_pf.journal_pending = v->nup.journal_pending;
    v->pending_pf.ready = true;
    snprintf(v->pending_pf.storage_label, sizeof(v->pending_pf.storage_label), "%s",
             v->install_to_sd ? "SD Card (HOME)" : "System Memory (NAND)");

    for (int i = 0; i < v->nup.count; i++) {
        const OvNupItem *it = &v->nup.items[i];
        if (!it->queued) continue;
        v->pending_queue_count++;
        v->pending_queue_size += it->size;
        v->pending_queue_need += it->est_nand_bytes ? it->est_nand_bytes : it->size;
    }
    v->pending_pf.required_bytes = v->pending_queue_need;
    v->pending_pf.space_ok = (q_ready && q_free >= v->pending_queue_need + OV_SPACE_HEADROOM);
    if (v->pending_pf.journal_pending) {
        v->pending_pf.hard_blocked = true;
        snprintf(v->pending_pf.hard_reason, sizeof(v->pending_pf.hard_reason),
                 "Unfinished switch journal detected. Clear journal before batch install.");
    } else if (!v->nup.nand_home_ready) {
        v->pending_pf.hard_blocked = true;
        snprintf(v->pending_pf.hard_reason, sizeof(v->pending_pf.hard_reason),
                 "%s HOME storage is not ready.", v->install_to_sd ? "SD Card" : "System Memory (NAND)");
    } else if (!v->pending_pf.space_ok) {
        v->pending_pf.hard_blocked = true;
        snprintf(v->pending_pf.hard_reason, sizeof(v->pending_pf.hard_reason),
                 "Not enough space on %s for the queued games (incl. 128 MB headroom).",
                 v->install_to_sd ? "SD Card (HOME)" : "System Memory (NAND)");
    }
    snprintf(v->pending_nup_name, sizeof(v->pending_nup_name), "Batch Install Queue (%d item%s)",
             v->pending_queue_count, v->pending_queue_count == 1 ? "" : "s");
    snprintf(v->pending_nup_path, sizeof(v->pending_nup_path), "Sequential install from NAND user:/project_spider/ + SD card");
    v->modal = V2_MODAL_CONFIRM_NUP_INSTALL;
}

static void do_nup_install(V2State *v) {
    const char *fmt = ov_nup_format_label(v->pending_nup_fmt);
    bool is_nup = (v->pending_nup_fmt == OV_DUMP_NUP);
    snprintf(v->prog_title, sizeof(v->prog_title), "Installing %s to HOME (%s)", fmt,
             v->install_to_sd ? "SD Card" : "System Memory");
    snprintf(v->prog_file, sizeof(v->prog_file), "%.255s", v->pending_nup_name);
    snprintf(v->prog_stage, sizeof(v->prog_stage), "%s",
             is_nup ? "Preparing direct NAND -> HOME stream..." : "Converting container & installing to HOME...");
    v->prog_done = 0;
    v->prog_total = 0;
    v->prog_pct = 0;
    v->prog_speed = 0;
    v->prog_cancel = false;
    v->prog_cancellable = true;
    v->modal = V2_MODAL_PROGRESS;
    g_nup_last_render = 0;
    render_frame();

    bool need_restart = false;
    char msg[400] = "";
    bool ok = ov_nup_install_path_to_home_target(&v->nup, v->pending_nup_path, v->install_to_sd, nup_progress_pump, NULL,
                                          &need_restart, msg, sizeof(msg));
    v->modal = V2_MODAL_NONE;
    ov_fs_refresh_space(&v->fs);
    ov_nup_scan(&v->nup, v->fs.user_info.mounted);
    clamp_list(v->nup.count, &v->nup_sel, &v->nup_scroll, 6);
    clamp_list(v->nup.home_count, &v->home_sel, &v->home_scroll, 6);

    if (ok) {
        v->post_nup_need_restart = need_restart;
        char del_note[96] = "";
        if (v->pending_auto_delete) {
            char derr[160] = "";
            if (ov_nup_delete_source(v->pending_nup_path, derr, sizeof(derr))) {
                snprintf(del_note, sizeof(del_note), " Source deleted.");
                ov_fs_refresh_space(&v->fs);
                ov_nup_scan(&v->nup, v->fs.user_info.mounted);
                clamp_list(v->nup.count, &v->nup_sel, &v->nup_scroll, 6);
            }
        }
        snprintf(v->post_nup_msg, sizeof(v->post_nup_msg), "%.300s%s", msg, del_note);
        // Auto-clear FunctionBlackList for every successful install (.nup/.nsp/.nsz/.xci/.xcz).
        // Already-cleared consoles are a read-only no-op; any error is logged and never
        // turns this successful installation into a failure.
        char bl_note[96] = "";
        if (ov_blacklist_auto_clear_on_install(bl_note, sizeof(bl_note)) == 1 && bl_note[0]) {
            size_t used = strlen(v->post_nup_msg);
            if (used + 1 < sizeof(v->post_nup_msg))
                snprintf(v->post_nup_msg + used, sizeof(v->post_nup_msg) - used, " %s", bl_note);
        }
        if (v->arcade_open) {
            v->arcade_install_done = true;
            snprintf(v->arcade_install_title, sizeof(v->arcade_install_title), "%.127s", v->pending_nup_name);
        }
        v->modal = V2_MODAL_POST_NUP_INSTALL;
    } else {
        info_reset(v, v->prog_cancel ? "Install cancelled" : "HOME install failed", !v->prog_cancel);
        info_add(v, "%.175s", msg[0] ? msg : "Unknown error");
        info_add(v, "Source: %.165s", v->pending_nup_path);
        v->modal = V2_MODAL_INFO;
    }
}


static void do_nup_queue_install(V2State *v) {
    // Snapshot queued paths & names so rescanning between items does not invalidate indices
    typedef struct { char path[512]; char name[128]; } QJob;
    QJob *jobs = (QJob *)calloc(OV_MAX_NUPS, sizeof(QJob));
    if (!jobs) return;
    int total = 0;
    for (int i = 0; i < v->nup.count && total < OV_MAX_NUPS; i++) {
        if (!v->nup.items[i].queued) continue;
        snprintf(jobs[total].path, sizeof(jobs[total].path), "%.511s", v->nup.items[i].path);
        snprintf(jobs[total].name, sizeof(jobs[total].name), "%.127s", v->nup.items[i].name);
        v->nup.items[i].queued = false;
        total++;
    }
    if (total == 0) { free(jobs); return; }

    int ok_cnt = 0, fail_cnt = 0, del_cnt = 0;
    bool any_restart = false;
    char last_err[200] = "";

    for (int i = 0; i < total; i++) {
        snprintf(v->prog_title, sizeof(v->prog_title), "Queue Install [%d/%d]", i + 1, total);
        snprintf(v->prog_file, sizeof(v->prog_file), "%.255s", jobs[i].name);
        snprintf(v->prog_stage, sizeof(v->prog_stage), "Starting installation...");
        v->prog_done = 0; v->prog_total = 0; v->prog_pct = 0; v->prog_speed = 0;
        v->prog_cancel = false; v->prog_cancellable = true;
        v->modal = V2_MODAL_PROGRESS;
        g_nup_last_render = 0;
        render_frame();

        bool nr = false;
        char msg[400] = "";
        bool ok = ov_nup_install_path_to_home_target(&v->nup, jobs[i].path, v->install_to_sd, nup_progress_pump, NULL,
                                              &nr, msg, sizeof(msg));
        if (nr) any_restart = true;
        if (ok) {
            ok_cnt++;
            if (v->pending_auto_delete) {
                char derr[160] = "";
                if (ov_nup_delete_source(jobs[i].path, derr, sizeof(derr))) del_cnt++;
            }
            ov_fs_refresh_space(&v->fs);
        } else {
            fail_cnt++;
            snprintf(last_err, sizeof(last_err), "%.199s", msg[0] ? msg : "Install failed");
            if (v->prog_cancel) break;
        }
    }
    free(jobs);

    v->modal = V2_MODAL_NONE;
    ov_fs_refresh_space(&v->fs);
    ov_nup_scan(&v->nup, v->fs.user_info.mounted);
    clamp_list(v->nup.count, &v->nup_sel, &v->nup_scroll, 6);
    clamp_list(v->nup.home_count, &v->home_sel, &v->home_scroll, 6);

    char bl_note[96] = "";
    if (ok_cnt > 0) ov_blacklist_auto_clear_on_install(bl_note, sizeof(bl_note));

    if (v->arcade_open && fail_cnt == 0) {
        v->arcade_install_done = true;
        snprintf(v->arcade_install_title, sizeof(v->arcade_install_title), "Queue Complete (%d games)", ok_cnt);
    }
    info_reset(v, fail_cnt == 0 ? "Queue Install Complete!" : "Queue Install Finished (with errors)", fail_cnt > 0);
    info_add(v, "Installed: %d / %d   •   Failed: %d   •   Sources auto-deleted: %d", ok_cnt, total, fail_cnt, del_cnt);
    if (bl_note[0]) info_add(v, "%s", bl_note);
    if (any_restart) info_add(v, "Note: seedswap-sig was deployed — relaunch kaiHEN once before playing.");
    if (last_err[0]) info_add(v, "Last error: %.165s", last_err);
    v->modal = V2_MODAL_INFO;
}

static bool g_launch_requested = false;

static void do_launch(V2State *v) {
    if (v->apps.count <= 0 || v->app_sel >= v->apps.count) return;
    const OvApp *a = &v->apps.apps[v->app_sel];
    if (!v->nextload_supported) {
        info_reset(v, "Cannot launch", true);
        info_add(v, "This loader does not support envSetNextLoad.");
        info_add(v, "Start OunceVault from hbmenu (kaiHEN).");
        v->modal = V2_MODAL_INFO;
        return;
    }
    snprintf(v->prog_title, sizeof(v->prog_title), "Copying to SD run slot");
    snprintf(v->prog_file, sizeof(v->prog_file), "%s", a->path);
    snprintf(v->prog_stage, sizeof(v->prog_stage), "Target: " OV_RUN_SLOT);
    v->prog_done = 0; v->prog_total = a->size ? a->size : 1; v->prog_speed = 0; v->prog_cancel = false; v->prog_cancellable = true;
    v->modal = V2_MODAL_PROGRESS;
    PumpT p = { armGetSystemTick() };
    char err[200];
    bool ok = ov_stage_run_slot(a->path, copy_pump, &p, err, sizeof(err));
    v->modal = V2_MODAL_NONE;
    if (!ok) {
        if (v->prog_cancel) show_toast(v, "Launch cancelled", ov_rgb(0xD9, 0xB4, 0x5A));
        else {
            info_reset(v, "Launch failed", true);
            info_add(v, "%s", err);
            info_add(v, "%s", a->path);
            v->modal = V2_MODAL_INFO;
        }
        return;
    }
    usb_stop(v);
    envSetNextLoad(OV_RUN_SLOT, "\"" OV_RUN_SLOT "\"");
    g_launch_requested = true;
}

static bool at_files_root(const AppState *st) {
    const char *cur = st->cur_path[st->active_tab];
    if (st->active_tab == TAB_USER) return strcmp(cur, OV_SAFE_ZONE_ROOT) == 0 || strcmp(cur, "user:/") == 0;
    if (st->active_tab == TAB_USER_ROOT) return strcmp(cur, "user:/") == 0;
    return strcmp(cur, "sdmc:/") == 0;
}

static void files_select_storage(V2State *v, StorageTab want) {
    AppState *st = &v->fs;
    if (want == TAB_USER_ROOT) {
        if (!st->user_info.mounted) {
            show_toast(v, "USER NAND is not mounted", ov_rgb(0xD9, 0x6B, 0x6B));
            return;
        }
        if (st->active_tab == TAB_USER_ROOT) {
            // Already on Root USER NAND: jump straight to user:/.
            if (strcmp(st->cur_path[TAB_USER_ROOT], "user:/") != 0) {
                snprintf(st->cur_path[TAB_USER_ROOT], OV_MAX_PATH, "user:/");
                refresh_all(v);
                show_toast(v, "Root: user:/", ov_rgb(0xD9, 0xB4, 0x5A));
            }
            return;
        }
        if (!v->files_root_user_confirmed) {
            v->files_root_return_tab = (int)st->active_tab;
            v->modal = V2_MODAL_CONFIRM_USER_ROOT;
            return;
        }
        st->active_tab = TAB_USER_ROOT;
        if (st->cur_path[TAB_USER_ROOT][0] == '\0')
            snprintf(st->cur_path[TAB_USER_ROOT], OV_MAX_PATH, "user:/");
        refresh_all(v);
        return;
    }
    if (st->active_tab != want) {
        st->active_tab = want;
        refresh_all(v);
        return;
    }
    // Already on this storage: jump straight to its root.
    const char *root = ov_files_root_for_tab(want);
    if (strcmp(st->cur_path[want], root) != 0) {
        snprintf(st->cur_path[want], OV_MAX_PATH, "%s", root);
        refresh_all(v);
        char msg[96];
        snprintf(msg, sizeof(msg), "Root: %s", root);
        show_toast(v, msg, ov_rgb(0x7A, 0xC2, 0x83));
    }
}


// ---------------- Files tab: move (D-pad Right picks up, Right again = Move Here, Left = cancel) ----------------
static bool files_move_pump(void *ctx, const OvMoveProgress *pr) {
    (void)ctx;
    V2State *v = g_v;
    padUpdate(g_pad);
    snprintf(v->prog_title, sizeof(v->prog_title), "Moving to the other storage");
    snprintf(v->prog_file, sizeof(v->prog_file), "%s", pr->current_file);
    v->prog_done = pr->bytes_done;
    v->prog_total = pr->bytes_total ? pr->bytes_total : 1;
    v->prog_speed = pr->speed_mbps;
    snprintf(v->prog_stage, sizeof(v->prog_stage), "Files %u / %u  •  source is deleted only after a verified copy",
             pr->files_done, pr->files_total);
    render_frame();
    u64 pk = padGetButtonsDown(g_pad) | touch_progress_buttons();
    theme_hotkey(pk);
    music_hotkey(pk);
    if (pk & HidNpadButton_B) return false;
    return appletMainLoop();
}

static void files_move_cancel(V2State *v) {
    if (!v->files_move_active) return;
    v->files_move_active = false;
    show_toast(v, "Move cancelled", ov_rgb(0xD9, 0xB4, 0x5A));
}

static void files_move_pick(V2State *v) {
    AppState *st = &v->fs;
    if (st->entry_count <= 0 || st->selected >= st->entry_count) return;
    const FileEntry *e = &st->entries[st->selected];
    char full[OV_MAX_PATH];
    ov_join_path(st->cur_path[st->active_tab], e->name, full, sizeof(full));
    char reason[192];
    if (ov_path_is_delete_protected(full, reason, sizeof(reason))) {
        show_toast(v, reason, ov_rgb(0xD9, 0xB4, 0x5A));
        return;
    }
    if (ov_path_has_traversal(full)) return;

    bool allowed;
    if (strncmp(full, "sdmc:/", 6) == 0) {
        allowed = strlen(full) > 6;
    } else if (strcasecmp(full, OV_SAFE_ZONE_ROOT) == 0) {
        allowed = false;
    } else if (ov_is_user_safe_zone_child(full)) {
        allowed = true;
    } else {
        allowed = v->files_root_user_confirmed && ov_is_root_user_nand_child(full) &&
                  strcasecmp(full, "user:/Contents") != 0 && strcasecmp(full, "user:/save") != 0;
    }
    if (!allowed) {
        show_toast(v, "READ-ONLY: this item cannot be moved", ov_rgb(0xD9, 0xB4, 0x5A));
        return;
    }
    v->files_move_active = true;
    v->files_move_is_dir = e->is_dir;
    snprintf(v->files_move_src, sizeof(v->files_move_src), "%s", full);
    snprintf(v->files_move_name, sizeof(v->files_move_name), "%s", e->name);
    char msg[192];
    snprintf(msg, sizeof(msg), "Moving: %.80s — open target folder, Right = Move Here, Left = Cancel", e->name);
    show_toast(v, msg, ov_rgb(0x6F, 0xA8, 0x9B));
}

static void files_move_here(V2State *v) {
    AppState *st = &v->fs;
    if (!v->files_move_active) return;
    const char *dest_dir = st->cur_path[st->active_tab];
    char dst[OV_MAX_PATH] = "";
    char reason[192];
    if (ov_path_is_delete_protected(v->files_move_src, reason, sizeof(reason))) {
        show_toast(v, reason, ov_rgb(0xD9, 0xB4, 0x5A));
        v->files_move_active = false;
        return;
    }
    bool cross = ov_move_device(v->files_move_src) != ov_move_device(dest_dir);

    OvMoveResult pre = ov_move_check(v->files_move_src, dest_dir, v->files_root_user_confirmed, dst, sizeof(dst));
    OvMoveResult res = pre;
    if (pre == OV_MOVE_OK) {
        if (cross) {
            v->prog_cancel = false;
            v->prog_cancellable = true;
            v->modal = V2_MODAL_PROGRESS;
        }
        res = ov_move_execute(v->files_move_src, dest_dir, v->files_root_user_confirmed,
                              cross ? files_move_pump : NULL, NULL, dst, sizeof(dst));
        if (cross) v->modal = V2_MODAL_NONE;
    }

    char msg[220];
    uint32_t col;
    if (res == OV_MOVE_OK) {
        snprintf(msg, sizeof(msg), "Moved '%.70s' -> %.120s", v->files_move_name, dest_dir);
        col = ov_rgb(0x7A, 0xC2, 0x83);
        v->files_move_active = false;
    } else if (res == OV_MOVE_COPIED_SRC_KEPT) {
        snprintf(msg, sizeof(msg), "%s", ov_move_result_text(res));
        col = ov_rgb(0xD9, 0xB4, 0x5A);
        v->files_move_active = false;
    } else if (res == OV_MOVE_SAME_PARENT) {
        snprintf(msg, sizeof(msg), "'%.70s' is already in this folder", v->files_move_name);
        col = ov_rgb(0xD9, 0xB4, 0x5A);
    } else {
        snprintf(msg, sizeof(msg), "%s", ov_move_result_text(res));
        col = ov_rgb(0xD9, 0x6B, 0x6B);
    }
    show_toast(v, msg, col);
    refresh_all(v);
}

static void files_action(V2State *v, u64 kdown) {
    AppState *st = &v->fs;
    if (v->files_move_active && (kdown & HidNpadButton_Left)) {
        files_move_cancel(v);
        kdown &= ~(u64)HidNpadButton_Left;
    }
    if (kdown & HidNpadButton_Right) {
        if (usb_busy_guard(v)) return;
        if (v->files_move_active) files_move_here(v);
        else files_move_pick(v);
        return;
    }
    if (kdown & HidNpadButton_ZL) {
        files_select_storage(v, TAB_USER);
    } else if (kdown & HidNpadButton_ZR) {
        files_select_storage(v, TAB_SD);
    } else if (kdown & HidNpadButton_StickL) {
        files_select_storage(v, TAB_USER_ROOT);
    }

    if (kdown & HidNpadButton_A) {
        if (st->entry_count > 0 && st->selected < st->entry_count) {
            const FileEntry *e = &st->entries[st->selected];
            char full[OV_MAX_PATH];
            ov_join_path(st->cur_path[st->active_tab], e->name, full, sizeof(full));
            if (e->is_dir) {
                if (!ov_path_has_traversal(full)) {
                    snprintf(st->cur_path[st->active_tab], OV_MAX_PATH, "%s", full);
                    files_list(v);
                }
            } else {
                char sz[32];
                ov_format_bytes(e->size, sz, sizeof(sz));
                info_reset(v, "File info", false);
                info_add(v, "%s", full);
                info_add(v, "Size: %s (%llu bytes)", sz, (unsigned long long)e->size);
                size_t l = strlen(e->name);
                bool files_dump = ov_nup_is_dump_name(e->name) && !ov_nup_is_appledouble(e->name) && e->name[0] != '.';
                bool files_dump_ok = files_dump && ((st->active_tab == TAB_USER && ov_can_delete_path(full)) ||
                                                   (st->active_tab == TAB_SD && strncmp(full, "sdmc:/", 6) == 0) ||
                                                   (st->active_tab == TAB_USER_ROOT && ov_is_root_user_nand_child(full)));
                if (files_dump_ok) {
                    if (usb_busy_guard(v)) return;
                    v->pending_is_queue = false;
                    v->pending_auto_delete = false;
                    OvDumpFormat fmt = ov_nup_format_from_name(e->name);
                    refresh_live_keys(v, false);
                    snprintf(v->pending_nup_path, sizeof(v->pending_nup_path), "%.511s", full);
                    snprintf(v->pending_nup_name, sizeof(v->pending_nup_name), "%.127s", e->name);
                    v->pending_nup_tid = 0;
                    v->pending_nup_size = e->size;
                    v->pending_nup_need = e->size;
                    v->pending_nup_fmt = fmt;
                    v->pending_nup_addons = 0;
                    v->pending_nup_keys_missing = (fmt != OV_DUMP_NUP && !v->nup.keys_present);
                    ov_nup_preflight_target(&v->nup, full, v->install_to_sd, &v->pending_pf);
                    v->modal = V2_MODAL_CONFIRM_NUP_INSTALL;
                    return;
                }
                if (l > 4 && strcasecmp(e->name + l - 4, ".nro") == 0) {
                    if (st->active_tab == TAB_SD) {
                        if (usb_busy_guard(v)) return;
                        OvFwdApp fapp;
                        if (ov_fwd_inspect_nro(full, &fapp)) {
                            prepare_fwd_confirm(v, &fapp);
                            return;
                        }
                    }
                    OvApp m;
                    memset(&m, 0, sizeof(m));
                    snprintf(m.file, sizeof(m.file), "%.255s", e->name);
                    if (ov_nro_read_meta(full, &m)) {
                        info_add(v, "NRO0 valid  •  %.120s", m.title);
                        info_add(v, "Author: %s  •  Version: %s", m.author, m.version);
                    } else {
                        info_add(v, "NRO0 header INVALID");
                    }
                }
                if (st->active_tab == TAB_USER && e->is_protected) info_add(v, "Read-only NAND entry (outside project_spider)");
                if (st->active_tab == TAB_USER_ROOT) info_add(v, "Root USER NAND (user:/) — unlocked for this session");
                v->modal = V2_MODAL_INFO;
            }
        }
    }

    if (kdown & HidNpadButton_B) {
        if (!at_files_root(st)) {
            char parent[OV_MAX_PATH];
            if (ov_parent_path(st->cur_path[st->active_tab], parent, sizeof(parent))) {
                snprintf(st->cur_path[st->active_tab], OV_MAX_PATH, "%s", parent);
                files_list(v);
            }
        }
    }

    if (v->files_move_active && (kdown & (HidNpadButton_X | HidNpadButton_Y))) {
        show_toast(v, "Move in progress: Right = Move Here, Left = Cancel", ov_rgb(0xD9, 0xB4, 0x5A));
        return;
    }

    if (kdown & HidNpadButton_X) {
        if (usb_busy_guard(v)) return;
        if (st->active_tab != TAB_SD) {
            show_toast(v, "Switch to SD CARD (ZR) to copy files into user:/project_spider/", ov_rgb(0x6F, 0xA8, 0x9B));
        } else if (!st->user_info.mounted) {
            show_toast(v, "USER partition is not mounted!", ov_rgb(0xD9, 0x6B, 0x6B));
        } else if (st->entry_count > 0 && st->selected < st->entry_count) {
            const FileEntry *e = &st->entries[st->selected];
            char src[OV_MAX_PATH], dst[OV_MAX_PATH];
            ov_join_path(st->cur_path[TAB_SD], e->name, src, sizeof(src));
            ov_join_path(OV_SAFE_ZONE_ROOT, e->name, dst, sizeof(dst));
            v->modal = V2_MODAL_PROGRESS;
            bool ok = ov_fs_copy_to_safe_zone(st, src, dst, files_copy_pump, NULL);
            v->modal = V2_MODAL_NONE;
            if (ok) {
                char msg[192];
                snprintf(msg, sizeof(msg), "Copied '%s' -> user:/project_spider/", e->name);
                show_toast(v, msg, ov_rgb(0x7A, 0xC2, 0x83));
            } else if (st->progress.cancel_requested) {
                show_toast(v, "Copy cancelled", ov_rgb(0xD9, 0xB4, 0x5A));
            } else {
                show_toast(v, "Copy failed (check free space)", ov_rgb(0xD9, 0x6B, 0x6B));
            }
            refresh_all(v);
        }
    }

    if (kdown & HidNpadButton_Y) {
        if (usb_busy_guard(v)) return;
        if (st->entry_count > 0 && st->selected < st->entry_count) {
            const FileEntry *e = &st->entries[st->selected];
            char full[OV_MAX_PATH];
            ov_join_path(st->cur_path[st->active_tab], e->name, full, sizeof(full));
            bool can_del = (st->active_tab == TAB_USER_ROOT) ? ov_is_root_user_nand_child(full) : ov_can_delete_path(full);
            char reason[192];
            if (ov_path_is_delete_protected(full, reason, sizeof(reason))) {
                show_toast(v, reason, ov_rgb(0xD9, 0xB4, 0x5A));
            } else if (!can_del) {
                show_toast(v, "READ-ONLY: Protected NAND path cannot be deleted!", ov_rgb(0xD9, 0xB4, 0x5A));
            } else {
                snprintf(st->confirm_target_path, OV_MAX_PATH, "%s", full);
                snprintf(st->confirm_target_name, sizeof(st->confirm_target_name), "%s", e->name);
                st->confirm_target_is_dir = e->is_dir;
                v->modal = V2_MODAL_CONFIRM_DELETE;
            }
        }
    }
}

// ---------------- touchscreen ----------------
static uint64_t g_touch_last_sample;
static bool     g_touch_have_sample;

static void touch_poll_hw(void) {
    static HidTouchScreenState states[17];
    size_t n = hidGetTouchScreenStates(states, 17);
    if (n > 17) n = 17;
    // states[0] is newest; walk oldest -> newest and skip samples already consumed.
    for (size_t k = n; k-- > 0;) {
        const HidTouchScreenState *ts = &states[k];
        if (g_touch_have_sample && ts->sampling_number <= g_touch_last_sample) continue;
        g_touch_last_sample = ts->sampling_number;
        g_touch_have_sample = true;
        int cnt = ts->count;
        if (cnt < 0) cnt = 0;
        if (cnt > 16) cnt = 16;
        int pick = 0;
        uint32_t tracked = 0;
        if (cnt > 0 && ov_touch_finger_down(&tracked)) {
            for (int j = 0; j < cnt; j++) {
                if (ts->touches[j].finger_id == tracked) { pick = j; break; }
            }
        }
        if (cnt > 0) {
            ov_touch_sample(cnt, (int)ts->touches[pick].x, (int)ts->touches[pick].y, ts->touches[pick].finger_id);
        } else {
            ov_touch_sample(0, 0, 0, 0);
        }
    }
}

static u64 touch_keys_to_pad(uint32_t keys) {
    u64 k = 0;
    if (keys & OV_KEY_A) k |= HidNpadButton_A;
    if (keys & OV_KEY_B) k |= HidNpadButton_B;
    if (keys & OV_KEY_X) k |= HidNpadButton_X;
    if (keys & OV_KEY_Y) k |= HidNpadButton_Y;
    if (keys & OV_KEY_L) k |= HidNpadButton_L;
    if (keys & OV_KEY_R) k |= HidNpadButton_R;
    if (keys & OV_KEY_ZL) k |= HidNpadButton_ZL;
    if (keys & OV_KEY_ZR) k |= HidNpadButton_ZR;
    if (keys & OV_KEY_PLUS) k |= HidNpadButton_Plus;
    if (keys & OV_KEY_MINUS) k |= HidNpadButton_Minus;
    if (keys & OV_KEY_LEFT) k |= HidNpadButton_Left;
    if (keys & OV_KEY_RIGHT) k |= HidNpadButton_Right;
    if (keys & OV_KEY_L3) k |= HidNpadButton_StickL;
    return k;
}

// Progress overlays: Cancel (-> B) or Play Arcade (-> Y) is honoured.
static u64 touch_progress_buttons(void) {
    touch_poll_hw();
    OvTouchOut o;
    ov_touch_take(&o);
    return touch_keys_to_pad(o.keys & (OV_KEY_B | OV_KEY_Y));
}

static bool arcade_poll_and_step(V2State *v, PadState *pad, u64 kdown, u64 kheld) {
    uint64_t now = armGetSystemTick();
    float dt = (g_arcade_last_tick != 0)
        ? (float)((double)armTicksToNs(now - g_arcade_last_tick) / 1e9)
        : (1.0f / 60.0f);
    g_arcade_last_tick = now;
    if (dt < 0.001f) dt = 0.001f;
    if (dt > 0.05f)  dt = 0.05f;

    OvArcadeInput inp;
    memset(&inp, 0, sizeof(inp));

    #define MAP_ARC(padb, arcb) do { if (kheld & (padb)) inp.held |= (arcb); if (kdown & (padb)) inp.down |= (arcb); } while (0)
    MAP_ARC(HidNpadButton_Left  | HidNpadButton_StickLLeft,  OV_ARC_LEFT);
    MAP_ARC(HidNpadButton_Right | HidNpadButton_StickLRight, OV_ARC_RIGHT);
    MAP_ARC(HidNpadButton_Up    | HidNpadButton_StickLUp,    OV_ARC_UP);
    MAP_ARC(HidNpadButton_Down  | HidNpadButton_StickLDown,  OV_ARC_DOWN);
    MAP_ARC(HidNpadButton_A,    OV_ARC_A);
    MAP_ARC(HidNpadButton_B,    OV_ARC_B);
    MAP_ARC(HidNpadButton_X,    OV_ARC_X);
    MAP_ARC(HidNpadButton_Y,    OV_ARC_Y);
    MAP_ARC(HidNpadButton_L,    OV_ARC_L);
    MAP_ARC(HidNpadButton_R,    OV_ARC_R);
    MAP_ARC(HidNpadButton_ZR,   OV_ARC_ZR);
    MAP_ARC(HidNpadButton_Plus, OV_ARC_PLUS);
    #undef MAP_ARC

    HidAnalogStickState sl = padGetStickPos(pad, 0);
    HidAnalogStickState sr = padGetStickPos(pad, 1);
    inp.stick_lx = (float)sl.x / 32767.0f;
    inp.stick_ly = -(float)sl.y / 32767.0f; // Switch +Y is up; arcade +Y is down
    inp.stick_rx = (float)sr.x / 32767.0f;
    inp.stick_ry = -(float)sr.y / 32767.0f;
    if (inp.stick_lx > -0.14f && inp.stick_lx < 0.14f) inp.stick_lx = 0.0f;
    if (inp.stick_ly > -0.14f && inp.stick_ly < 0.14f) inp.stick_ly = 0.0f;
    if (inp.stick_rx > -0.14f && inp.stick_rx < 0.14f) inp.stick_rx = 0.0f;
    if (inp.stick_ry > -0.14f && inp.stick_ry < 0.14f) inp.stick_ry = 0.0f;

    // Raw continuous touchscreen samples for smooth Fruit Slice swipes & direct touch controls
    static HidTouchScreenState states[17];
    size_t n = hidGetTouchScreenStates(states, 17);
    if (n > 17) n = 17;
    bool now_down = g_arcade_prev_touch;
    int  cur_x = g_arcade_last_tx;
    int  cur_y = g_arcade_last_ty;
    for (size_t k = n; k-- > 0;) {
        const HidTouchScreenState *ts = &states[k];
        if (g_touch_have_sample && ts->sampling_number <= g_touch_last_sample) continue;
        g_touch_last_sample = ts->sampling_number;
        g_touch_have_sample = true;
        if (ts->count > 0) {
            int tx = (int)ts->touches[0].x;
            int ty = (int)ts->touches[0].y;
            if (!now_down) inp.touch_just_pressed = true;
            now_down = true;
            cur_x = tx;
            cur_y = ty;
            if (inp.touch_sample_count < OV_ARCADE_MAX_TOUCH_SAMPLES) {
                inp.touch_sx[inp.touch_sample_count] = (int16_t)tx;
                inp.touch_sy[inp.touch_sample_count] = (int16_t)ty;
                inp.touch_sample_count++;
            }
        } else {
            if (now_down) inp.touch_just_released = true;
            now_down = false;
        }
    }
    inp.touch_down = now_down;
    inp.touch_x = cur_x;
    inp.touch_y = cur_y;
    g_arcade_prev_touch = now_down;
    g_arcade_last_tx = cur_x;
    g_arcade_last_ty = cur_y;

    return ov_arcade_step(&v->arcade, &inp, dt);
}

static void touch_select_row(V2State *v, int list, int idx, u64 *kdown, u64 *kheld) {
    if (list == OV_LIST_THEMES) {
        if (idx >= 0 && idx < ov_theme_count()) {
            v->theme_focus_sec = 0;
            v->theme_sel = idx;
            ov_theme_set(idx);
            ov_ui_settings_save();
            char msg[96];
            snprintf(msg, sizeof(msg), "Theme: %s", ov_theme_name(idx));
            show_toast(v, msg, ov_rgb(0x7A, 0xC2, 0x83));
        }
        return;
    }
    if (list == OV_LIST_BGM) {
        if (idx >= 0 && idx < OV_BGM_COUNT) {
            v->theme_focus_sec = 2;
            v->bgm_sel = idx;
            ov_audio_set_track(idx);
            ov_ui_settings_save();
            char msg[96];
            snprintf(msg, sizeof(msg), "Music: %s", ov_audio_track_name(idx));
            show_toast(v, msg, ov_rgb(0x7A, 0xC2, 0x83));
        }
        return;
    }
    if (list == OV_LIST_LAYOUTS) {
        if (idx >= 0 && idx < ov_layout_count()) {
            v->theme_focus_sec = 1;
            v->layout_sel = idx;
            ov_layout_set((OvUiLayout)idx);
            ov_ui_settings_save();
            char msg[96];
            snprintf(msg, sizeof(msg), "Layout: %s", ov_layout_name(idx));
            show_toast(v, msg, ov_rgb(0x6F, 0xA8, 0x9B));
        }
        return;
    }
    int *sel = NULL, *scroll = NULL, count = 0, rows = 1;
    switch (list) {
    case OV_LIST_APPS:        sel = &v->app_sel; scroll = &v->app_scroll; count = v->apps.count; rows = 8; break;
    case OV_LIST_NUP_DUMPS:   sel = &v->nup_sel; scroll = &v->nup_scroll; count = v->nup.count; rows = 6; break;
    case OV_LIST_HOME:        sel = &v->home_sel; scroll = &v->home_scroll; count = v->nup.home_count; rows = 6; break;
    case OV_LIST_INCOMPLETE:  sel = &v->inc_sel; scroll = &v->inc_scroll; count = v->nup.incomplete_count; rows = 5; break;
    case OV_LIST_FWD:         sel = &v->fwd_sel; scroll = &v->fwd_scroll; count = v->fwd.count; rows = 7; break;
    case OV_LIST_KH_PLUGINS:  sel = &v->kaihen.plugin_sel; scroll = &v->kaihen.plugin_scroll; count = v->kaihen.plugin_count; rows = 7; break;
    case OV_LIST_KH_MODS:     sel = &v->kaihen.mod_sel; scroll = &v->kaihen.mod_scroll; count = v->kaihen.mod_count; rows = 7; break;
    case OV_LIST_MODINST:     sel = &v->modinst.sel; scroll = &v->modinst.scroll; count = v->modinst.count; rows = 7; break;
    case OV_LIST_FILES:       sel = &v->fs.selected; scroll = &v->fs.scroll_offset; count = v->fs.entry_count; rows = 8; break;
    case OV_LIST_SAVE_SLOTS:  sel = &v->saves.slot_sel; scroll = &v->saves.slot_scroll; count = v->saves.slot_count; rows = 5; break;
    case OV_LIST_SAVE_BACKUPS: sel = &v->saves.backup_sel; scroll = &v->saves.backup_scroll; count = v->saves.backup_count; rows = 5; break;
    case OV_LIST_SAVE_FOUND:  sel = &v->saves.found_sel; scroll = &v->saves.found_scroll; count = v->saves.found_count; rows = 5; break;
    case OV_LIST_COVER:       sel = &v->cover.sel; scroll = &v->cover.scroll; count = v->cover.count; rows = 6; break;
    case OV_LIST_MOD_PICK:    sel = &v->mod_pick_sel; scroll = &v->mod_pick_scroll; count = v->nup.home_count; rows = 7; break;
    case OV_LIST_EXTRAS:      sel = &v->extras_sel; scroll = &v->extras_scroll; count = extras_visible_count(v); rows = OV_EXTRAS_ROWS; break;
    default: return;
    }
    if (idx < 0 || idx >= count) return;
    if (list == OV_LIST_EXTRAS && v->extras_info) return;
    if (ov_touch_row_activates(*sel, idx)) {
        *kdown |= HidNpadButton_A;   // second tap on the selected row = A (confirmations still apply)
    } else {
        *sel = idx;
        clamp_list(count, sel, scroll, rows);
    }
    (void)kheld;
}

static void touch_scroll_list(V2State *v, int list, int steps) {
    if (steps == 0) return;
    int *sel = NULL, *scroll = NULL, count = 0, rows = 1;
    if (list == OV_LIST_LOG) {
        int nl = count_log_lines();
        int max_sc = nl > 19 ? nl - 19 : 0;
        v->log_scroll += steps;
        if (v->log_scroll < 0) v->log_scroll = 0;
        if (v->log_scroll > max_sc) v->log_scroll = max_sc;
        return;
    }
    switch (list) {
    case OV_LIST_APPS:        sel = &v->app_sel; scroll = &v->app_scroll; count = v->apps.count; rows = 8; break;
    case OV_LIST_NUP_DUMPS:   sel = &v->nup_sel; scroll = &v->nup_scroll; count = v->nup.count; rows = 6; break;
    case OV_LIST_HOME:        sel = &v->home_sel; scroll = &v->home_scroll; count = v->nup.home_count; rows = 6; break;
    case OV_LIST_INCOMPLETE:  sel = &v->inc_sel; scroll = &v->inc_scroll; count = v->nup.incomplete_count; rows = 5; break;
    case OV_LIST_FWD:         sel = &v->fwd_sel; scroll = &v->fwd_scroll; count = v->fwd.count; rows = 7; break;
    case OV_LIST_KH_PLUGINS:  sel = &v->kaihen.plugin_sel; scroll = &v->kaihen.plugin_scroll; count = v->kaihen.plugin_count; rows = 7; break;
    case OV_LIST_KH_MODS:     sel = &v->kaihen.mod_sel; scroll = &v->kaihen.mod_scroll; count = v->kaihen.mod_count; rows = 7; break;
    case OV_LIST_MODINST:     sel = &v->modinst.sel; scroll = &v->modinst.scroll; count = v->modinst.count; rows = 7; break;
    case OV_LIST_FILES:       sel = &v->fs.selected; scroll = &v->fs.scroll_offset; count = v->fs.entry_count; rows = 8; break;
    case OV_LIST_SAVE_SLOTS:  sel = &v->saves.slot_sel; scroll = &v->saves.slot_scroll; count = v->saves.slot_count; rows = 5; break;
    case OV_LIST_SAVE_BACKUPS: sel = &v->saves.backup_sel; scroll = &v->saves.backup_scroll; count = v->saves.backup_count; rows = 5; break;
    case OV_LIST_SAVE_FOUND:  sel = &v->saves.found_sel; scroll = &v->saves.found_scroll; count = v->saves.found_count; rows = 5; break;
    case OV_LIST_COVER:       sel = &v->cover.sel; scroll = &v->cover.scroll; count = v->cover.count; rows = 6; break;
    case OV_LIST_MOD_PICK:    sel = &v->mod_pick_sel; scroll = &v->mod_pick_scroll; count = v->nup.home_count; rows = 7; break;
    case OV_LIST_EXTRAS:      sel = &v->extras_sel; scroll = &v->extras_scroll; count = extras_visible_count(v); rows = OV_EXTRAS_ROWS; break;
    default: return;
    }
    if (count <= 0) return;
    int ns = *sel + steps;
    if (ns < 0) ns = 0;
    if (ns >= count) ns = count - 1;
    *sel = ns;
    clamp_list(count, sel, scroll, rows);
}

static void touch_set_subtab(V2State *v, int group, int idx) {
    switch (group) {
    case OV_SUB_GAMES:
        if (v->tab == V2_TAB_NUP && v->modal == V2_MODAL_NONE && idx >= 0 && idx < 3) {
            v->nup.view_mode = (OvNupView)idx;
            clamp_list(v->nup.incomplete_count, &v->inc_sel, &v->inc_scroll, 5);
        }
        break;
    case OV_SUB_KAIHEN:
        if (v->tab == V2_TAB_KAIHEN && v->modal == V2_MODAL_NONE && idx >= 0 && idx < 3) {
            v->modinst.subview = idx;
            if (v->modinst.subview == 2 && !v->modinst.scanned) modinst_rescan(v);
        }
        break;
    case OV_SUB_FILES:
        if (v->tab == V2_TAB_FILES && v->modal == V2_MODAL_NONE) {
            StorageTab want = idx == 0 ? TAB_USER : (idx == 1 ? TAB_SD : TAB_USER_ROOT);
            if (idx >= 0 && idx <= 2) files_select_storage(v, want);
        }
        break;
    case OV_SUB_EXTRAS:
        if (v->modal == V2_MODAL_EXTRAS && idx >= 0 && idx < 6) {
            v->extras_info = false;
            v->extras_filter = idx;
            v->extras_sel = v->extras_scroll = 0;
            extras_clamp(v);
        }
        break;
    case OV_SUB_SAVES:
        if (v->modal == V2_MODAL_SAVES && idx >= 0 && idx < OV_SAVE_MODE_COUNT) {
            v->saves.mode = idx;
            if (v->saves.mode == OV_SAVE_MODE_EVERYWHERE && !v->saves.everywhere_scanned) {
                saves_run_everywhere_scan(v);
            }
        }
        break;
    default: break;
    }
}

// Called once per main-loop frame, before input is dispatched.
static void touch_apply(V2State *v, u64 *kdown, u64 *kheld) {
    ov_touch_set_blocked(false);
    touch_poll_hw();
    OvTouchOut o;
    ov_touch_take(&o);

    *kdown |= touch_keys_to_pad(o.keys);

    if (o.scroll_steps != 0) touch_scroll_list(v, o.scroll_list, o.scroll_steps);

    if (!o.tap) return;
    if (o.tap_kind == OV_HIT_TAB) {
        if (v->modal == V2_MODAL_NONE && o.tap_index >= 0 && o.tap_index < V2_TAB_COUNT && o.tap_index != (int)v->tab) {
            int dir = o.tap_index - (int)v->tab;
            // switch_tab moves by +/-1; step until the requested tab (guards included).
            int guard = 0;
            while ((int)v->tab != o.tap_index && guard++ < V2_TAB_COUNT) {
                V2Tab before = v->tab;
                switch_tab(v, dir > 0 ? 1 : -1);
                if (v->tab == before) break;
            }
        }
    } else if (o.tap_kind == OV_HIT_SUBTAB) {
        touch_set_subtab(v, o.tap_arg, o.tap_index);
    } else if (o.tap_kind == OV_HIT_ROW) {
        touch_select_row(v, o.tap_arg, o.tap_index, kdown, kheld);
    } else if (o.tap_kind == OV_HIT_TARGET) {
        *kdown |= HidNpadButton_StickL;
    }
}


/* Keep Switch 2 awake while OunceVault is running (especially during long USB-C streams). */
extern void app_log(const char *fmt, ...);
static bool g_antisleep_active = false;
static bool g_antisleep_auto_ok = false;
static bool g_antisleep_media_ok = false;
static bool g_antisleep_idle_ok = false;

static void ov_antisleep_restore(void) {
    if (!g_antisleep_active) return;
    g_antisleep_active = false;
    if (g_antisleep_auto_ok)  appletSetAutoSleepDisabled(false);
    if (g_antisleep_media_ok) appletSetMediaPlaybackState(false);
    if (g_antisleep_idle_ok)  appletSetIdleTimeDetectionExtension(AppletIdleTimeDetectionExtension_None);
    g_antisleep_auto_ok = false;
    g_antisleep_media_ok = false;
    g_antisleep_idle_ok = false;
}

static void ov_antisleep_enable(void) {
    if (g_antisleep_active) return;
    Result rc_auto  = appletSetAutoSleepDisabled(true);
    Result rc_media = appletSetMediaPlaybackState(true);
    Result rc_idle  = appletSetIdleTimeDetectionExtension(AppletIdleTimeDetectionExtension_Extended);
    g_antisleep_auto_ok  = R_SUCCEEDED(rc_auto);
    g_antisleep_media_ok = R_SUCCEEDED(rc_media);
    g_antisleep_idle_ok  = R_SUCCEEDED(rc_idle);
    g_antisleep_active = true;
    atexit(ov_antisleep_restore);
    app_log("Auto-sleep lock: auto=%s(0x%X) media=%s(0x%X) idle=%s(0x%X)",
            g_antisleep_auto_ok ? "ok" : "skip", (unsigned)rc_auto,
            g_antisleep_media_ok ? "ok" : "skip", (unsigned)rc_media,
            g_antisleep_idle_ok ? "ok" : "skip", (unsigned)rc_idle);
}

int main(int argc, char *argv[]) {
    ov_protect_capture_running_nro(argc, argv);

    NWindow *win = nwindowGetDefault();
    Framebuffer fb;
    Result rc = framebufferCreate(&fb, win, OV_SCREEN_W, OV_SCREEN_H, PIXEL_FORMAT_RGBA_8888, 2);
    if (R_FAILED(rc)) return 0;
    rc = framebufferMakeLinear(&fb);
    if (R_FAILED(rc)) { framebufferClose(&fb); return 0; }
    if (!ov_gfx_init()) { framebufferClose(&fb); return 0; }
    ov_theme_load();
    ov_audio_start();
    ov_antisleep_enable();

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    hidInitializeTouchScreen();

    static V2State v;
    memset(&v, 0, sizeof(v));
    g_fb = &fb; g_pad = &pad; g_v = &v;

    v.fs.active_tab = TAB_USER;
    ov_fs_init(&v.fs);
    ov_protect_discover_fallback(v.fs.user_info.mounted);
    if (v.fs.user_info.mounted) mkdir("user:/project_spider/mods", 0777);
    mkdir("sdmc:/switch/ouncevault/mods", 0777);
    // Files tab roots: user:/project_spider, sdmc:/ and user:/
    if (v.fs.user_info.mounted) snprintf(v.fs.cur_path[TAB_USER], OV_MAX_PATH, "%s", OV_SAFE_ZONE_ROOT);
    snprintf(v.fs.cur_path[TAB_USER_ROOT], OV_MAX_PATH, "user:/");
    v.files_root_user_confirmed = false;
    v.usb_root_user_on = false;
    ov_mtp_set_root_user_enabled(false);
    // Files tab SD Card starts at the real SD root sdmc:/ (B can always go up to it).
    snprintf(v.fs.cur_path[TAB_SD], OV_MAX_PATH, "sdmc:/");
    files_list(&v);
    ov_ss_set_pad(&pad);
    ov_icons_init();
    ov_nup_init(&v.nup);
    ov_nup_scan(&v.nup, v.fs.user_info.mounted);
    ov_apps_scan(&v.apps, v.fs.user_info.mounted);
    v.nextload_supported = envHasNextLoad();
    v.theme_sel = ov_theme_get();
    v.layout_sel = (int)ov_layout_get();
    v.bgm_sel = ov_audio_get_track();
    ov_arcade_init(&v.arcade);
    ov_arcade_scores_load(&v.arcade);
    v.tab = V2_TAB_USB;
    usb_start(&v);

    int repeat_dir = 0, repeat_timer = 0;

    while (appletMainLoop()) {
        v.frame_counter++;
        if (v.toast.frames_left > 0) v.toast.frames_left--;
        padUpdate(&pad);
        u64 kdown = padGetButtonsDown(&pad);
        u64 kheld = padGetButtons(&pad);

        if (v.usb_running) ov_mtp_sync_ui(&v.fs);
        {
            static bool prev_usb_active = false;
            static bool prev_usb_stream = false;
            bool cur_active = usb_is_active_transfer(&v);
            if (cur_active) {
                if (ov_mtp_is_stream_busy() || v.fs.mtp.stream_finalizing) prev_usb_stream = true;
            } else if (prev_usb_active) {
                ov_fs_refresh_space(&v.fs);
                if (v.tab == V2_TAB_FILES) files_list(&v);
                else if (v.tab == V2_TAB_NUP) {
                    ov_nup_scan(&v.nup, v.fs.user_info.mounted);
                    clamp_list(v.nup.count, &v.nup_sel, &v.nup_scroll, 6);
                    clamp_list(v.nup.home_count, &v.home_sel, &v.home_scroll, 6);
                    clamp_list(v.nup.incomplete_count, &v.inc_sel, &v.inc_scroll, 5);
                } else if (v.tab == V2_TAB_LAUNCHER) {
                    ov_apps_scan(&v.apps, v.fs.user_info.mounted);
                }
                if (v.tab != V2_TAB_USB) {
                    if (v.fs.mtp.has_error) {
                        show_toast(&v, v.fs.mtp.status_text[0] ? v.fs.mtp.status_text : "USB Transfer Failed",
                                   ov_rgb(0xD9, 0x6B, 0x6B));
                    } else if (prev_usb_stream || v.fs.mtp.stream_done_ok) {
                        show_toast(&v, "USB Install Complete!", ov_rgb(0x7A, 0xC2, 0x83));
                    } else {
                        show_toast(&v, "Transfer Complete!", ov_rgb(0x7A, 0xC2, 0x83));
                    }
                }
                prev_usb_stream = false;
            }
            prev_usb_active = cur_active;
        }

        if (v.arcade_open) {
            theme_hotkey(kdown);
            music_hotkey(kdown);
            arcade_update_progress(&v);
            if (!arcade_poll_and_step(&v, &pad, kdown, kheld)) {
                v.arcade_open = false;
                ov_touch_reset();
            }
            render_frame();
            continue;
        }

        touch_apply(&v, &kdown, &kheld);

        theme_hotkey(kdown);
        music_hotkey(kdown);

        {
            static unsigned seen_keys_generation;
            unsigned generation = ov_keyscan_generation();
            if (generation != seen_keys_generation && v.modal != V2_MODAL_PROGRESS &&
                !(v.usb_running && ov_mtp_is_stream_busy())) {
                seen_keys_generation = generation;
                refresh_live_keys(&v, true);
                if (v.modal == V2_MODAL_CONFIRM_NUP_INSTALL && !v.pending_is_queue) {
                    ov_nup_preflight_target(&v.nup, v.pending_nup_path, v.install_to_sd, &v.pending_pf);
                    v.pending_nup_keys_missing = v.pending_pf.needs_keys && !v.pending_pf.keys_ok;
                } else if (v.modal == V2_MODAL_CONFIRM_FWD_INSTALL) {
                    const OvDonor *dn = (v.fwd.donor_count > 0 && v.fwd.donor_sel >= 0 && v.fwd.donor_sel < v.fwd.donor_count)
                                            ? &v.fwd.donors[v.fwd.donor_sel] : NULL;
                    v.pending_fwd_opts.install_to_home = (dn && dn->sw2 && dn->has_codeinfo && v.nup.keys_present);
                }
            }
        }

        if (kdown & HidNpadButton_Plus) {
            if (!usb_busy_guard(&v)) {
                break;
            }
        }

        // Extras Finder: closing the install confirm / cover picker / Save Data Manager goes back to it.
        if (v.extras_return && v.modal == V2_MODAL_NONE) {
            v.extras_return = false;
            if (v.tab == V2_TAB_NUP && v.nup.view_mode == OV_NUP_VIEW_HOME &&
                v.extras_home_idx >= 0 && v.extras_home_idx < v.nup.home_count) {
                extras_scan_current(&v);
                v.modal = V2_MODAL_EXTRAS;
            }
        }

        // Cover picker: keep the live preview in sync with the selection; free it once closed.
        if (v.modal == V2_MODAL_COVER) ov_cover_sync_preview(&v.cover);
        else if (v.cover.preview_rgba || v.cover.preview_idx != -1) ov_cover_free_preview(&v.cover);

        // ---- modals ----
        if (v.modal == V2_MODAL_EXTRAS) {
            extras_modal_input(&v, kdown);
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_INFO) {
            if (kdown & (HidNpadButton_A | HidNpadButton_B)) v.modal = V2_MODAL_NONE;
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_CONFIRM_USER_ROOT) {
            if (kdown & HidNpadButton_B) {
                v.modal = V2_MODAL_NONE;
            } else if (kdown & HidNpadButton_A) {
                v.files_root_user_confirmed = true;
                v.modal = V2_MODAL_NONE;
                v.fs.active_tab = TAB_USER_ROOT;
                snprintf(v.fs.cur_path[TAB_USER_ROOT], OV_MAX_PATH, "user:/");
                refresh_all(&v);
            }
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_CONFIRM_USER_ROOT_USB) {
            if (kdown & HidNpadButton_B) {
                v.modal = V2_MODAL_NONE;
            } else if (kdown & HidNpadButton_A) {
                v.modal = V2_MODAL_NONE;
                if (v.usb_running && ov_mtp_is_stream_busy()) {
                    show_toast(&v, "Wait until the USB transfer finishes", ov_rgb(0xD9, 0xB4, 0x5A));
                } else {
                    v.usb_root_user_on = true;
                    ov_mtp_set_root_user_enabled(true);
                    if (v.usb_running) {
                        usb_stop(&v);
                        usb_start(&v);
                    }
                    show_toast(&v, "Root USER NAND over USB: ON", ov_rgb(0xD9, 0xB4, 0x5A));
                }
            }
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_CONFIRM_DELETE) {
            if (kdown & HidNpadButton_B) v.modal = V2_MODAL_NONE;
            else if (kdown & HidNpadButton_A) {
                if (usb_busy_guard(&v)) { render_frame(); continue; }
                char reason[192];
                bool protected_path = ov_path_is_delete_protected(v.fs.confirm_target_path, reason, sizeof(reason));
                bool deleted = false;
                if (!protected_path) {
                    deleted = (v.fs.active_tab == TAB_USER_ROOT)
                        ? ov_fs_delete_user_root(v.fs.confirm_target_path)
                        : ov_fs_delete_safe(v.fs.confirm_target_path);
                }
                if (protected_path) {
                    show_toast(&v, reason, ov_rgb(0xD9, 0xB4, 0x5A));
                } else if (deleted) {
                    show_toast(&v, "Deleted successfully", ov_rgb(0x7A, 0xC2, 0x83));
                    refresh_all(&v);
                } else {
                    show_toast(&v, "Delete blocked or failed!", ov_rgb(0xD9, 0x6B, 0x6B));
                }
                v.modal = V2_MODAL_NONE;
            }
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_CONFIRM_LAUNCH) {
            if (kdown & HidNpadButton_B) v.modal = V2_MODAL_NONE;
            else if (kdown & HidNpadButton_A) {
                if (usb_busy_guard(&v)) { render_frame(); continue; }
                v.modal = V2_MODAL_NONE;
                do_launch(&v);
                if (g_launch_requested) break;
            }
            render_frame();
            continue;
        }

        if (v.modal == V2_MODAL_CONFIRM_NUP_INSTALL) {
            if (kdown & HidNpadButton_B) v.modal = V2_MODAL_NONE;
            else if (kdown & HidNpadButton_StickL) {
                v.install_to_sd = !v.install_to_sd;
                if (v.pending_is_queue) prepare_nup_queue_confirm(&v);
                else ov_nup_preflight_target(&v.nup, v.pending_nup_path, v.install_to_sd, &v.pending_pf);
                show_toast(&v, v.install_to_sd ? "Install target: SD Card (HOME)" : "Install target: NAND (HOME)",
                           ov_rgb(0x6F, 0xA8, 0x9B));
            }
            else if (kdown & HidNpadButton_X) {
                v.pending_auto_delete = !v.pending_auto_delete;
            } else if (v.pending_pf.journal_pending && (kdown & HidNpadButton_Y)) {
                v.modal = V2_MODAL_NONE;
                open_incomplete_view(&v);
            } else if ((kdown & HidNpadButton_A) && !v.pending_pf.hard_blocked) {
                if (usb_busy_guard(&v)) { render_frame(); continue; }
                v.modal = V2_MODAL_NONE;
                if (v.pending_is_queue) do_nup_queue_install(&v);
                else do_nup_install(&v);
            }
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_SAVES) {
            if (kdown & HidNpadButton_B) {
                v.modal = V2_MODAL_NONE;
            } else if (kdown & HidNpadButton_L) {
                v.saves.mode = (v.saves.mode + OV_SAVE_MODE_COUNT - 1) % OV_SAVE_MODE_COUNT;
                if (v.saves.mode == OV_SAVE_MODE_EVERYWHERE && !v.saves.everywhere_scanned) {
                    saves_run_everywhere_scan(&v);
                }
            } else if (kdown & (HidNpadButton_R | HidNpadButton_X)) {
                v.saves.mode = (v.saves.mode + 1) % OV_SAVE_MODE_COUNT;
                if (v.saves.mode == OV_SAVE_MODE_EVERYWHERE && !v.saves.everywhere_scanned) {
                    saves_run_everywhere_scan(&v);
                }
            } else if (kdown & HidNpadButton_Y) {
                int prev_mode = v.saves.mode;
                uint64_t tid = v.saves.app_id;
                char tname[128];
                snprintf(tname, sizeof(tname), "%.127s", v.saves.title_name);
                saves_open_for_home(&v, tid, tname);
                v.saves.mode = prev_mode;
                if (prev_mode == OV_SAVE_MODE_EVERYWHERE) {
                    saves_run_everywhere_scan(&v);
                }
                show_toast(&v, "Rescanned saves (SD + NAND + System)", ov_rgb(0x6F, 0xA8, 0x9B));
            } else if (kdown & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
                if (v.saves.mode == OV_SAVE_MODE_BACKUP && v.saves.slot_count > 0) {
                    v.saves.slot_sel = (v.saves.slot_sel + v.saves.slot_count - 1) % v.saves.slot_count;
                    clamp_list(v.saves.slot_count, &v.saves.slot_sel, &v.saves.slot_scroll, 5);
                } else if (v.saves.mode == OV_SAVE_MODE_RESTORE && v.saves.backup_count > 0) {
                    v.saves.backup_sel = (v.saves.backup_sel + v.saves.backup_count - 1) % v.saves.backup_count;
                    clamp_list(v.saves.backup_count, &v.saves.backup_sel, &v.saves.backup_scroll, 5);
                } else if (v.saves.mode == OV_SAVE_MODE_EVERYWHERE && v.saves.found_count > 0) {
                    v.saves.found_sel = (v.saves.found_sel + v.saves.found_count - 1) % v.saves.found_count;
                    clamp_list(v.saves.found_count, &v.saves.found_sel, &v.saves.found_scroll, 5);
                }
            } else if (kdown & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
                if (v.saves.mode == OV_SAVE_MODE_BACKUP && v.saves.slot_count > 0) {
                    v.saves.slot_sel = (v.saves.slot_sel + 1) % v.saves.slot_count;
                    clamp_list(v.saves.slot_count, &v.saves.slot_sel, &v.saves.slot_scroll, 5);
                } else if (v.saves.mode == OV_SAVE_MODE_RESTORE && v.saves.backup_count > 0) {
                    v.saves.backup_sel = (v.saves.backup_sel + 1) % v.saves.backup_count;
                    clamp_list(v.saves.backup_count, &v.saves.backup_sel, &v.saves.backup_scroll, 5);
                } else if (v.saves.mode == OV_SAVE_MODE_EVERYWHERE && v.saves.found_count > 0) {
                    v.saves.found_sel = (v.saves.found_sel + 1) % v.saves.found_count;
                    clamp_list(v.saves.found_count, &v.saves.found_sel, &v.saves.found_scroll, 5);
                }
            } else if (kdown & HidNpadButton_A) {
                if (usb_busy_guard(&v)) { render_frame(); continue; }
                char smsg[256] = "";
                bool ok = false;
                if (v.saves.mode == OV_SAVE_MODE_BACKUP && v.saves.slot_count > 0) {
                    ok = ov_saves_backup(&v.saves, v.saves.slot_sel, smsg, sizeof(smsg));
                } else if (v.saves.mode == OV_SAVE_MODE_RESTORE && v.saves.backup_count > 0) {
                    ok = ov_saves_restore_entry(&v.saves, &v.saves.backups[v.saves.backup_sel], smsg, sizeof(smsg));
                } else if (v.saves.mode == OV_SAVE_MODE_EVERYWHERE && v.saves.found_count > 0) {
                    ok = ov_saves_restore_entry(&v.saves, &v.saves.found[v.saves.found_sel], smsg, sizeof(smsg));
                } else {
                    snprintf(smsg, sizeof(smsg), "Nothing selected.");
                }
                v.saves.last_ok = ok;
                snprintf(v.saves.last_msg, sizeof(v.saves.last_msg), "%.255s", smsg);
                ov_fs_refresh_space(&v.fs);
                show_toast(&v, smsg, ok ? ov_rgb(0x7A, 0xC2, 0x83) : ov_rgb(0xD9, 0x6B, 0x6B));
            } else if (kdown & HidNpadButton_ZR) {
                if (usb_busy_guard(&v)) { render_frame(); continue; }
                const OvSaveFound *ent = NULL;
                if (v.saves.mode == OV_SAVE_MODE_EVERYWHERE && v.saves.found_count > 0) {
                    ent = &v.saves.found[v.saves.found_sel];
                } else if (v.saves.mode == OV_SAVE_MODE_RESTORE && v.saves.backup_count > 0) {
                    ent = &v.saves.backups[v.saves.backup_sel];
                }
                if (ent) {
                    char smsg[256] = "";
                    bool ok = ov_saves_copy_to_nand(&v.saves, ent, smsg, sizeof(smsg));
                    v.saves.last_ok = ok;
                    snprintf(v.saves.last_msg, sizeof(v.saves.last_msg), "%.255s", smsg);
                    ov_fs_refresh_space(&v.fs);
                    show_toast(&v, smsg, ok ? ov_rgb(0x7A, 0xC2, 0x83) : ov_rgb(0xD9, 0x6B, 0x6B));
                }
            }
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_COVER) {
            if (((kdown & HidNpadButton_A) && v.cover.count > 0) ||
                ((kdown & HidNpadButton_X) && v.cover.has_backup))
                refresh_live_keys(&v, false);
            if (kdown & HidNpadButton_B) {
                v.modal = V2_MODAL_NONE;
            } else if (kdown & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
                if (v.cover.count > 0) {
                    v.cover.sel = (v.cover.sel + v.cover.count - 1) % v.cover.count;
                    clamp_list(v.cover.count, &v.cover.sel, &v.cover.scroll, 6);
                }
            } else if (kdown & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
                if (v.cover.count > 0) {
                    v.cover.sel = (v.cover.sel + 1) % v.cover.count;
                    clamp_list(v.cover.count, &v.cover.sel, &v.cover.scroll, 6);
                }
            } else if (kdown & HidNpadButton_Y) {
                uint64_t aid = v.cover.app_id;
                char tname[128];
                snprintf(tname, sizeof(tname), "%.127s", v.cover.title_name);
                refresh_live_keys(&v, false);
                ov_cover_scan(&v.cover, aid, tname, v.fs.user_info.mounted);
                show_toast(&v, "Rescanned cover folders", ov_rgb(0x6F, 0xA8, 0x9B));
            } else if ((kdown & HidNpadButton_A) && v.cover.count > 0 && v.nup.keys_present) {
                if (usb_busy_guard(&v)) { render_frame(); continue; }
                v.prog_done = 0; v.prog_total = 100; v.prog_pct = 35;
                v.prog_cancel = false; v.prog_cancellable = false;
                snprintf(v.prog_title, sizeof(v.prog_title), "Applying Custom Cover to HOME");
                snprintf(v.prog_file, sizeof(v.prog_file), "%.255s", v.cover.items[v.cover.sel].name);
                snprintf(v.prog_stage, sizeof(v.prog_stage), "Resizing to 256x256 JPEG & rebuilding Control NCA...");
                v.modal = V2_MODAL_PROGRESS;
                render_frame();
                char cmsg[256] = "";
                bool ok = ov_cover_apply(&v.cover, v.cover.sel, v.nup.keys_path, cmsg, sizeof(cmsg));
                if (ok) {
                    ov_icons_invalidate_all();
                    ov_nup_scan(&v.nup, v.fs.user_info.mounted);
                }
                v.modal = V2_MODAL_COVER;
                show_toast(&v, cmsg, ok ? ov_rgb(0x7A, 0xC2, 0x83) : ov_rgb(0xD9, 0x6B, 0x6B));
            } else if ((kdown & HidNpadButton_X) && v.cover.has_backup && v.nup.keys_present) {
                if (usb_busy_guard(&v)) { render_frame(); continue; }
                v.prog_done = 0; v.prog_total = 100; v.prog_pct = 50;
                v.prog_cancel = false; v.prog_cancellable = false;
                snprintf(v.prog_title, sizeof(v.prog_title), "Restoring Original Cover");
                snprintf(v.prog_file, sizeof(v.prog_file), "%.127s", v.cover.title_name);
                snprintf(v.prog_stage, sizeof(v.prog_stage), "Restoring backed-up Control NCA & refreshing HOME...");
                v.modal = V2_MODAL_PROGRESS;
                render_frame();
                char cmsg[256] = "";
                bool ok = ov_cover_restore(&v.cover, v.nup.keys_path, cmsg, sizeof(cmsg));
                if (ok) {
                    ov_icons_invalidate_all();
                    ov_nup_scan(&v.nup, v.fs.user_info.mounted);
                }
                v.modal = V2_MODAL_COVER;
                show_toast(&v, cmsg, ok ? ov_rgb(0x7A, 0xC2, 0x83) : ov_rgb(0xD9, 0x6B, 0x6B));
            }
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_MOD_CONFIRM) {
            if (kdown & HidNpadButton_B) {
                v.modal = V2_MODAL_NONE;
            } else if (kdown & HidNpadButton_X) {
                mod_open_picker(&v);
            } else if (kdown & HidNpadButton_A) {
                if (usb_busy_guard(&v)) { render_frame(); continue; }
                mod_do_install(&v);
            }
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_MOD_PICK) {
            int pd = 0;
            if (kdown & (HidNpadButton_Up | HidNpadButton_StickLUp)) pd = -1;
            else if (kdown & (HidNpadButton_Down | HidNpadButton_StickLDown)) pd = 1;
            if (pd && v.nup.home_count > 0) {
                v.mod_pick_sel = (v.mod_pick_sel + pd + v.nup.home_count) % v.nup.home_count;
                clamp_list(v.nup.home_count, &v.mod_pick_sel, &v.mod_pick_scroll, 7);
            } else if (kdown & HidNpadButton_B) {
                v.modal = V2_MODAL_NONE;
            } else if ((kdown & HidNpadButton_A) && v.nup.home_count > 0 && v.mod_pick_sel < v.nup.home_count) {
                snprintf(v.mod_target_tid, sizeof(v.mod_target_tid), "%016llX",
                         (unsigned long long)v.nup.home[v.mod_pick_sel].app_id);
                snprintf(v.mod_target_name, sizeof(v.mod_target_name), "%.127s", v.nup.home[v.mod_pick_sel].name);
                v.modal = V2_MODAL_MOD_CONFIRM;
            }
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_MOD_POST) {
            if (kdown & (HidNpadButton_A | HidNpadButton_B)) {
                v.modal = V2_MODAL_NONE;
                modinst_rescan(&v);
            } else if ((kdown & HidNpadButton_Y) && v.mod_last_source_exists) {
                if (usb_busy_guard(&v)) { render_frame(); continue; }
                char dmsg[200] = "";
                bool ok = ov_modinst_delete_source(&v.mod_last_installed, dmsg, sizeof(dmsg));
                v.modal = V2_MODAL_NONE;
                modinst_rescan(&v);
                ov_fs_refresh_space(&v.fs);
                show_toast(&v, dmsg, ok ? ov_rgb(0x7A, 0xC2, 0x83) : ov_rgb(0xD9, 0x6B, 0x6B));
            }
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_CONFIRM_MOD_UNINSTALL) {
            if (kdown & HidNpadButton_B) {
                v.modal = V2_MODAL_NONE;
            } else if (kdown & HidNpadButton_A) {
                if (usb_busy_guard(&v)) { render_frame(); continue; }
                char umsg[300] = "";
                bool ok = false;
                if (v.kaihen.mod_sel >= 0 && v.kaihen.mod_sel < v.kaihen.mod_count) {
                    char tid[20];
                    snprintf(tid, sizeof(tid), "%s", v.kaihen.mods[v.kaihen.mod_sel].tid_hex);
                    ok = ov_modinst_uninstall_tid(tid, umsg, sizeof(umsg));
                }
                v.modal = V2_MODAL_NONE;
                ov_kaihen_scan(&v.kaihen, &v.nup);
                ov_fs_refresh_space(&v.fs);
                show_toast(&v, umsg, ok ? ov_rgb(0x7A, 0xC2, 0x83) : ov_rgb(0xD9, 0x6B, 0x6B));
            }
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_CONFIRM_KAIHEN_CRIT) {
            if (kdown & HidNpadButton_B) {
                v.modal = V2_MODAL_NONE;
            } else if (kdown & HidNpadButton_A) {
                if (usb_busy_guard(&v)) { render_frame(); continue; }
                char kmsg[256] = "";
                bool ok = ov_kaihen_toggle_plugin(&v.kaihen, v.pending_kh_plugin_idx, kmsg, sizeof(kmsg));
                v.modal = V2_MODAL_NONE;
                show_toast(&v, kmsg, ok ? ov_rgb(0xD9, 0xB4, 0x5A) : ov_rgb(0xD9, 0x6B, 0x6B));
            }
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_POST_NUP_INSTALL) {
            if (kdown & (HidNpadButton_A | HidNpadButton_B)) {
                v.modal = V2_MODAL_NONE;
            } else if (kdown & HidNpadButton_Y) {
                if (usb_busy_guard(&v)) { render_frame(); continue; }
                char derr[160] = "";
                if (ov_nup_delete_source(v.pending_nup_path, derr, sizeof(derr))) {
                    show_toast(&v, "Source dump deleted - NAND space freed!", ov_rgb(0x7A, 0xC2, 0x83));
                    ov_fs_refresh_space(&v.fs);
                    ov_nup_scan(&v.nup, v.fs.user_info.mounted);
                    clamp_list(v.nup.count, &v.nup_sel, &v.nup_scroll, 6);
                } else {
                    show_toast(&v, derr[0] ? derr : "Delete failed", ov_rgb(0xD9, 0x6B, 0x6B));
                }
                v.modal = V2_MODAL_NONE;
            }
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_CONFIRM_HOME_REMOVE) {
            if (kdown & HidNpadButton_B) v.modal = V2_MODAL_NONE;
            else if (kdown & HidNpadButton_A) {
                if (usb_busy_guard(&v)) { render_frame(); continue; }
                int ridx = (v.pending_remove_home_idx >= 0 && v.pending_remove_home_idx < v.nup.home_count)
                               ? v.pending_remove_home_idx : v.home_sel;
                char rmsg[320] = "";
                bool ok = ov_nup_home_remove(&v.nup, ridx, rmsg, sizeof(rmsg));
                v.modal = V2_MODAL_NONE;
                v.pending_remove_home_idx = -1;
                ov_fs_refresh_space(&v.fs);
                ov_nup_scan(&v.nup, v.fs.user_info.mounted);
                clamp_list(v.nup.home_count, &v.home_sel, &v.home_scroll, 6);
                clamp_list(v.nup.incomplete_count, &v.inc_sel, &v.inc_scroll, 5);
                show_toast(&v, rmsg, ok ? ov_rgb(0x7A, 0xC2, 0x83) : ov_rgb(0xD9, 0x6B, 0x6B));
            }
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_BLACKLIST) {
            if (kdown & HidNpadButton_B) {
                v.modal = V2_MODAL_NONE;
            } else if ((kdown & HidNpadButton_A) && v.bl_status.sysdata_ok && v.bl_status.bcat_save_found) {
                char bmsg[320] = "";
                bool ok = ov_blacklist_clear(bmsg, sizeof(bmsg));
                v.modal = V2_MODAL_NONE;
                if (ok) {
                    show_toast(&v, "FunctionBlackList cleared! Reboot Switch 2 once to apply.", ov_rgb(0x7A, 0xC2, 0x83));
                } else {
                    info_reset(&v, "FunctionBlackList patch failed", true);
                    info_add(&v, "%.175s", bmsg[0] ? bmsg : "Check Log tab for details.");
                    v.modal = V2_MODAL_INFO;
                }
            } else if ((kdown & HidNpadButton_X) && v.bl_status.backup_exists && v.bl_status.bcat_save_found) {
                char bmsg[320] = "";
                bool ok = ov_blacklist_restore(bmsg, sizeof(bmsg));
                v.modal = V2_MODAL_NONE;
                if (ok) {
                    show_toast(&v, "FunctionBlackList backup restored! Reboot Switch 2 once to apply.", ov_rgb(0x7A, 0xC2, 0x83));
                } else {
                    info_reset(&v, "FunctionBlackList restore failed", true);
                    info_add(&v, "%.175s", bmsg[0] ? bmsg : "Check Log tab for details.");
                    v.modal = V2_MODAL_INFO;
                }
            }
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_CONFIRM_FWD_INSTALL) {
            const OvDonor *dn = (v.fwd.donor_count > 0 && v.fwd.donor_sel >= 0 && v.fwd.donor_sel < v.fwd.donor_count)
                                    ? &v.fwd.donors[v.fwd.donor_sel] : NULL;
            bool hard_block = (!v.pending_fwd_app.valid_nro || v.pending_fwd_app.has_spaces || !dn || !dn->sw2);
            if (kdown & HidNpadButton_B) {
                v.modal = V2_MODAL_NONE;
            } else if (kdown & HidNpadButton_X) {
                v.pending_fwd_opts.no_user_select = !v.pending_fwd_opts.no_user_select;
            } else if (kdown & HidNpadButton_L) {
                v.pending_fwd_opts.return_to_menu = !v.pending_fwd_opts.return_to_menu;
            } else if (kdown & HidNpadButton_Y) {
                v.pending_fwd_salt++;
                v.pending_fwd_opts.title_id = ov_fwd_compute_tid(dn, v.pending_fwd_app.sd_path, v.pending_fwd_salt);
            } else if ((kdown & HidNpadButton_R) && v.fwd.donor_count > 1) {
                v.fwd.donor_sel = (v.fwd.donor_sel + 1) % v.fwd.donor_count;
                const OvDonor *ndn = &v.fwd.donors[v.fwd.donor_sel];
                v.pending_fwd_opts.title_id = ov_fwd_compute_tid(ndn, v.pending_fwd_app.sd_path, v.pending_fwd_salt);
            } else if ((kdown & HidNpadButton_A) && !hard_block) {
                if (usb_busy_guard(&v)) { render_frame(); continue; }
                v.modal = V2_MODAL_NONE;
                do_fwd_install(&v);
            }
            render_frame();
            continue;
        }

        // ---- tabs ----
        if (kdown & HidNpadButton_L) switch_tab(&v, -1);
        else if (kdown & HidNpadButton_R) switch_tab(&v, +1);

        // ---- navigation ----
        int cur_dir = 0;
        if (kheld & HidNpadButton_AnyUp) cur_dir = -1;
        else if (kheld & HidNpadButton_AnyDown) cur_dir = 1;
        bool step = false;
        if (cur_dir != 0) {
            if (cur_dir != repeat_dir || (kdown & (HidNpadButton_AnyUp | HidNpadButton_AnyDown))) {
                repeat_dir = cur_dir; repeat_timer = 18; step = true;
            } else if (--repeat_timer <= 0) {
                repeat_timer = 4; step = true;
            }
        } else {
            repeat_dir = 0; repeat_timer = 0;
        }
        if (step) {
            if (v.tab == V2_TAB_NUP) {
                if (v.nup.view_mode == OV_NUP_VIEW_DUMPS && v.nup.count > 0) {
                    v.nup_sel = (v.nup_sel + cur_dir + v.nup.count) % v.nup.count;
                    clamp_list(v.nup.count, &v.nup_sel, &v.nup_scroll, 6);
                } else if (v.nup.view_mode == OV_NUP_VIEW_HOME && v.nup.home_count > 0) {
                    v.home_sel = (v.home_sel + cur_dir + v.nup.home_count) % v.nup.home_count;
                    clamp_list(v.nup.home_count, &v.home_sel, &v.home_scroll, 6);
                } else if (v.nup.view_mode == OV_NUP_VIEW_INCOMPLETE && v.nup.incomplete_count > 0) {
                    v.inc_sel = (v.inc_sel + cur_dir + v.nup.incomplete_count) % v.nup.incomplete_count;
                    clamp_list(v.nup.incomplete_count, &v.inc_sel, &v.inc_scroll, 5);
                }
            } else if (v.tab == V2_TAB_LOG) {
                int nl = count_log_lines();
                int max_sc = nl > 19 ? nl - 19 : 0;
                v.log_scroll += cur_dir;
                if (v.log_scroll < 0) v.log_scroll = 0;
                if (v.log_scroll > max_sc) v.log_scroll = max_sc;
            } else if (v.tab == V2_TAB_LAUNCHER && v.apps.count > 0) {
                v.app_sel = (v.app_sel + cur_dir + v.apps.count) % v.apps.count;
                clamp_list(v.apps.count, &v.app_sel, &v.app_scroll, 8);
            } else if (v.tab == V2_TAB_FORWARDERS && v.fwd.count > 0) {
                v.fwd_sel = (v.fwd_sel + cur_dir + v.fwd.count) % v.fwd.count;
                clamp_list(v.fwd.count, &v.fwd_sel, &v.fwd_scroll, 7);
            } else if (v.tab == V2_TAB_KAIHEN) {
                if (v.modinst.subview == 0 && v.kaihen.plugin_count > 0) {
                    v.kaihen.plugin_sel = (v.kaihen.plugin_sel + cur_dir + v.kaihen.plugin_count) % v.kaihen.plugin_count;
                    clamp_list(v.kaihen.plugin_count, &v.kaihen.plugin_sel, &v.kaihen.plugin_scroll, 7);
                } else if (v.modinst.subview == 1 && v.kaihen.mod_count > 0) {
                    v.kaihen.mod_sel = (v.kaihen.mod_sel + cur_dir + v.kaihen.mod_count) % v.kaihen.mod_count;
                    clamp_list(v.kaihen.mod_count, &v.kaihen.mod_sel, &v.kaihen.mod_scroll, 7);
                } else if (v.modinst.subview == 2 && v.modinst.count > 0) {
                    v.modinst.sel = (v.modinst.sel + cur_dir + v.modinst.count) % v.modinst.count;
                    clamp_list(v.modinst.count, &v.modinst.sel, &v.modinst.scroll, 7);
                }
            } else if (v.tab == V2_TAB_FILES && v.fs.entry_count > 0) {
                v.fs.selected = (v.fs.selected + cur_dir + v.fs.entry_count) % v.fs.entry_count;
                clamp_list(v.fs.entry_count, &v.fs.selected, &v.fs.scroll_offset, 8);
            }
        }

        // ---- per-tab actions ----
        if (usb_is_active_transfer(&v) && (kdown & HidNpadButton_Y)) {
            arcade_open_overlay(&v);
            render_frame();
            continue;
        }
        if (v.tab == V2_TAB_USB) {
            if (kdown & HidNpadButton_X) {
                if (!v.usb_running) {
                    usb_start(&v);
                    if (v.usb_running) show_toast(&v, "USB-C MTP started", ov_rgb(0x7A, 0xC2, 0x83));
                } else if (!usb_busy_guard(&v)) {
                    usb_stop(&v);
                    show_toast(&v, "USB-C MTP stopped", ov_rgb(0x6F, 0xA8, 0x9B));
                }
            } else if (kdown & HidNpadButton_StickL) {
                arcade_open_overlay(&v);
            } else if (kdown & HidNpadButton_Y) {
                if (v.usb_root_user_on) {
                    v.usb_root_user_on = false;
                    ov_mtp_set_root_user_enabled(false);
                    if (v.usb_running) {
                        usb_stop(&v);
                        usb_start(&v);
                    }
                    show_toast(&v, "Root USER NAND over USB: OFF", ov_rgb(0x6F, 0xA8, 0x9B));
                } else {
                    v.modal = V2_MODAL_CONFIRM_USER_ROOT_USB;
                }
            }
        } else if (v.tab == V2_TAB_NUP) {
            if (kdown & HidNpadButton_X) {
                v.nup.view_mode = (OvNupView)(((int)v.nup.view_mode + 1) % 3);
                clamp_list(v.nup.incomplete_count, &v.inc_sel, &v.inc_scroll, 5);
            } else if (v.nup.view_mode == OV_NUP_VIEW_DUMPS) {
                if (kdown & HidNpadButton_ZL) {
                    if (!usb_busy_guard(&v)) {
                        char pmsg[240] = "";
                        bool ok = ov_nup_deploy_plugin(&v.nup, pmsg, sizeof(pmsg));
                        info_reset(&v, ok ? "kaiHEN sig plugin (v1.13.0)" : "Plugin deploy failed", !ok);
                        info_add(&v, "%.175s", pmsg);
                        v.modal = V2_MODAL_INFO;
                    }
                } else if ((kdown & HidNpadButton_ZR) && v.nup.count > 0 && v.nup_sel < v.nup.count) {
                    OvNupItem *it = &v.nup.items[v.nup_sel];
                    if (!it->queued) refresh_live_keys(&v, false);
                    if (!it->valid || it->keys_missing) {
                        show_toast(&v, "Cannot queue invalid or key-locked dump", ov_rgb(0xD9, 0x6B, 0x6B));
                    } else {
                        it->queued = !it->queued;
                        char qmsg[96];
                        snprintf(qmsg, sizeof(qmsg), "%s (%d queued)",
                                 it->queued ? "Added to install queue" : "Removed from queue",
                                 count_queued_dumps(&v.nup));
                        show_toast(&v, qmsg, ov_rgb(0x6F, 0xA8, 0x9B));
                    }
                } else if ((kdown & HidNpadButton_A) && v.nup.count > 0 && v.nup_sel < v.nup.count) {
                    if (!usb_busy_guard(&v)) {
                        if (count_queued_dumps(&v.nup) > 0) {
                            prepare_nup_queue_confirm(&v);
                        } else {
                            const OvNupItem *it = &v.nup.items[v.nup_sel];
                            prepare_nup_confirm_from_item(&v, it);
                        }
                    }
                } else if (kdown & HidNpadButton_Y) {
                    ov_icons_invalidate_all();
                    ov_fs_refresh_space(&v.fs);
                    ov_nup_scan(&v.nup, v.fs.user_info.mounted);
                    clamp_list(v.nup.count, &v.nup_sel, &v.nup_scroll, 6);
                    clamp_list(v.nup.incomplete_count, &v.inc_sel, &v.inc_scroll, 5);
                    show_toast(&v, "Rescanned NAND user:/project_spider/ + SD card", ov_rgb(0x6F, 0xA8, 0x9B));
                } else if (kdown & HidNpadButton_StickL) {
                    v.install_to_sd = !v.install_to_sd;
                    show_toast(&v, v.install_to_sd ? "Install target: SD Card (HOME)" : "Install target: NAND (HOME)",
                               ov_rgb(0x6F, 0xA8, 0x9B));
                }
            } else if (v.nup.view_mode == OV_NUP_VIEW_HOME) {
                if ((kdown & HidNpadButton_A) && v.nup.home_count > 0 && v.home_sel < v.nup.home_count) {
                    if (!usb_busy_guard(&v)) {
                        char rmsg[320] = "";
                        bool ok = ov_nup_home_repair(&v.nup, v.home_sel, rmsg, sizeof(rmsg));
                        ov_nup_scan(&v.nup, v.fs.user_info.mounted);
                        show_toast(&v, rmsg, ok ? ov_rgb(0x7A, 0xC2, 0x83) : ov_rgb(0xD9, 0x6B, 0x6B));
                    }
                } else if ((kdown & HidNpadButton_B) && v.nup.home_count > 0 && v.home_sel < v.nup.home_count) {
                    if (!usb_busy_guard(&v)) {
                        const OvHomeTitle *ht = &v.nup.home[v.home_sel];
                        ov_cover_scan(&v.cover, ht->app_id, ht->name, v.fs.user_info.mounted);
                        v.modal = V2_MODAL_COVER;
                    }
                } else if ((kdown & HidNpadButton_ZR) && v.nup.home_count > 0 && v.home_sel < v.nup.home_count) {
                    if (!usb_busy_guard(&v)) {
                        const OvHomeTitle *ht = &v.nup.home[v.home_sel];
                        saves_open_for_home(&v, ht->app_id, ht->name);
                        v.modal = V2_MODAL_SAVES;
                    }
                } else if ((kdown & HidNpadButton_Y) && v.nup.home_count > 0 && v.home_sel < v.nup.home_count) {
                    if (!usb_busy_guard(&v)) {
                        v.pending_remove_home_idx = v.home_sel;
                        v.modal = V2_MODAL_CONFIRM_HOME_REMOVE;
                    }
                } else if ((kdown & HidNpadButton_StickL) && v.nup.home_count > 0 && v.home_sel < v.nup.home_count) {
                    if (!usb_busy_guard(&v)) extras_open_for_home(&v);
                } else if (kdown & HidNpadButton_ZL) {
                    if (!usb_busy_guard(&v)) {
                        ov_blacklist_probe(&v.bl_status);
                        v.modal = V2_MODAL_BLACKLIST;
                    }
                }
            } else {
                // OV_NUP_VIEW_INCOMPLETE: clean up interrupted installs or clear pending journal
                if ((kdown & HidNpadButton_ZL) && v.nup.journal_pending) {
                    if (!usb_busy_guard(&v)) {
                        char jmsg[240] = "";
                        bool ok = ov_nup_clear_journal(&v.nup, jmsg, sizeof(jmsg));
                        show_toast(&v, jmsg, ok ? ov_rgb(0x7A, 0xC2, 0x83) : ov_rgb(0xD9, 0x6B, 0x6B));
                    }
                } else if ((kdown & (HidNpadButton_A | HidNpadButton_Y)) && v.nup.incomplete_count > 0) {
                    if (!usb_busy_guard(&v)) {
                        int hidx = find_incomplete_home_idx(&v.nup, v.inc_sel);
                        if (hidx >= 0) {
                            v.pending_remove_home_idx = hidx;
                            v.modal = V2_MODAL_CONFIRM_HOME_REMOVE;
                        }
                    }
                }
            }
        } else if (v.tab == V2_TAB_LAUNCHER) {
            if ((kdown & HidNpadButton_A) && v.apps.count > 0) {
                if (!usb_busy_guard(&v)) v.modal = V2_MODAL_CONFIRM_LAUNCH;
            }
            if (kdown & HidNpadButton_X) {
                if (!usb_busy_guard(&v)) {
                    ov_apps_scan(&v.apps, v.fs.user_info.mounted);
                    clamp_list(v.apps.count, &v.app_sel, &v.app_scroll, 8);
                    show_toast(&v, "Rescanned " OV_APPS_DIR, ov_rgb(0x6F, 0xA8, 0x9B));
                }
            }
        } else if (v.tab == V2_TAB_FORWARDERS) {
            if ((kdown & HidNpadButton_A) && v.fwd.count > 0 && v.fwd_sel < v.fwd.count) {
                if (!usb_busy_guard(&v)) prepare_fwd_confirm(&v, &v.fwd.apps[v.fwd_sel]);
            } else if ((kdown & HidNpadButton_X) && v.fwd.donor_count > 1) {
                v.fwd.donor_sel = (v.fwd.donor_sel + 1) % v.fwd.donor_count;
                char dmsg[140];
                snprintf(dmsg, sizeof(dmsg), "Donor: %s (%016llX)",
                         v.fwd.donors[v.fwd.donor_sel].label,
                         (unsigned long long)v.fwd.donors[v.fwd.donor_sel].host_pid);
                show_toast(&v, dmsg, ov_rgb(0x6F, 0xA8, 0x9B));
            } else if (kdown & HidNpadButton_Y) {
                v.prog_done = 0; v.prog_total = 100; v.prog_pct = 25;
                v.prog_cancel = false; v.prog_cancellable = false;
                snprintf(v.prog_title, sizeof(v.prog_title), "Rescanning & Harvesting SW2 Donors");
                snprintf(v.prog_file, sizeof(v.prog_file), "sdmc:/switch/ + console titles");
                snprintf(v.prog_stage, sizeof(v.prog_stage), "Checking installed Switch 2 titles for RSA-3072 donor...");
                v.modal = V2_MODAL_PROGRESS;
                render_frame();
                int got = ov_fwd_harvest_console_donors(3);
                v.prog_pct = 75;
                snprintf(v.prog_stage, sizeof(v.prog_stage), "Scanning SD homebrew .nro files...");
                render_frame();
                ov_fwd_scan(&v.fwd);
                v.fwd.harvested_count = got;
                v.modal = V2_MODAL_NONE;
                clamp_list(v.fwd.count, &v.fwd_sel, &v.fwd_scroll, 7);
                char rmsg[140];
                snprintf(rmsg, sizeof(rmsg), "Found %d .nro app(s), %d donor(s)%s",
                         v.fwd.count, v.fwd.donor_count, got > 0 ? " (harvested!)" : "");
                show_toast(&v, rmsg, ov_rgb(0x7A, 0xC2, 0x83));
            }
        } else if (v.tab == V2_TAB_KAIHEN) {
            bool next_view = (kdown & (HidNpadButton_ZR)) || ((kdown & HidNpadButton_X) && v.modinst.subview != 1);
            bool prev_view = (kdown & HidNpadButton_ZL);
            if (next_view || prev_view) {
                v.modinst.subview = (v.modinst.subview + (prev_view ? 2 : 1)) % 3;
                if (v.modinst.subview == 2 && !v.modinst.scanned) modinst_rescan(&v);
            } else if (kdown & HidNpadButton_Y) {
                ov_kaihen_scan(&v.kaihen, &v.nup);
                modinst_rescan(&v);
                show_toast(&v, v.modinst.subview == 2 ? "Rescanned mod drop folders" : "Rescanned kaiHEN plugins & LayeredFS mods",
                           ov_rgb(0x6F, 0xA8, 0x9B));
            } else if ((kdown & HidNpadButton_X) && v.modinst.subview == 1) {
                if (!usb_busy_guard(&v) && v.kaihen.mod_count > 0 && v.kaihen.mod_sel < v.kaihen.mod_count) {
                    const OvKhMod *km = &v.kaihen.mods[v.kaihen.mod_sel];
                    if (ov_modinst_manifest_count(km->tid_hex) > 0) {
                        v.modal = V2_MODAL_CONFIRM_MOD_UNINSTALL;
                    } else {
                        show_toast(&v, "No OunceVault install record for this title (nothing to uninstall safely)",
                                   ov_rgb(0xD9, 0xB4, 0x5A));
                    }
                }
            } else if (kdown & HidNpadButton_A) {
                if (usb_busy_guard(&v)) { /* read-only browsing allowed */ }
                else if (v.modinst.subview == 0 && v.kaihen.plugin_count > 0 && v.kaihen.plugin_sel < v.kaihen.plugin_count) {
                    const OvKhPlugin *pl = &v.kaihen.plugins[v.kaihen.plugin_sel];
                    if (pl->is_critical && pl->boot_enabled) {
                        v.pending_kh_plugin_idx = v.kaihen.plugin_sel;
                        v.modal = V2_MODAL_CONFIRM_KAIHEN_CRIT;
                    } else {
                        char kmsg[256] = "";
                        bool ok = ov_kaihen_toggle_plugin(&v.kaihen, v.kaihen.plugin_sel, kmsg, sizeof(kmsg));
                        show_toast(&v, kmsg, ok ? ov_rgb(0x7A, 0xC2, 0x83) : ov_rgb(0xD9, 0x6B, 0x6B));
                    }
                } else if (v.modinst.subview == 1 && v.kaihen.mod_count > 0 && v.kaihen.mod_sel < v.kaihen.mod_count) {
                    char kmsg[256] = "";
                    bool ok = ov_kaihen_toggle_mod(&v.kaihen, v.kaihen.mod_sel, kmsg, sizeof(kmsg));
                    show_toast(&v, kmsg, ok ? ov_rgb(0x7A, 0xC2, 0x83) : ov_rgb(0xD9, 0x6B, 0x6B));
                } else if (v.modinst.subview == 2 && v.modinst.count > 0 && v.modinst.sel < v.modinst.count) {
                    const OvStagedMod *sm = &v.modinst.items[v.modinst.sel];
                    if (!sm->valid) {
                        show_toast(&v, sm->note[0] ? sm->note : "Not a recognised LayeredFS mod", ov_rgb(0xD9, 0x6B, 0x6B));
                    } else if (sm->needs_game_pick) {
                        v.mod_target_tid[0] = 0;
                        mod_open_picker(&v);
                    } else {
                        snprintf(v.mod_target_tid, sizeof(v.mod_target_tid), "%s", sm->tid_hex);
                        mod_lookup_name(&v, v.mod_target_tid);
                        v.modal = V2_MODAL_MOD_CONFIRM;
                    }
                }
            }
        } else if (v.tab == V2_TAB_FILES) {
            files_action(&v, kdown);
            clamp_list(v.fs.entry_count, &v.fs.selected, &v.fs.scroll_offset, 8);
        } else if (v.tab == V2_TAB_THEMES) {
            if (kdown & HidNpadButton_StickL) {
                arcade_open_overlay(&v);
            }
            if (kdown & (HidNpadButton_X | HidNpadButton_ZL | HidNpadButton_ZR)) {
                v.theme_focus_sec = (v.theme_focus_sec + 1) % 3;
            }
            if (v.theme_focus_sec == 0) {
                int old_sel = v.theme_sel;
                int cnt = ov_theme_count();
                int col = v.theme_sel % 3;
                int row = v.theme_sel / 3;
                if (kdown & (HidNpadButton_Left | HidNpadButton_StickLLeft)) {
                    if (col > 0) v.theme_sel--;
                } else if (kdown & (HidNpadButton_Right | HidNpadButton_StickLRight)) {
                    if (col < 2 && v.theme_sel + 1 < cnt) v.theme_sel++;
                    else v.theme_focus_sec = 1;
                } else if (kdown & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
                    if (row > 0) v.theme_sel -= 3;
                } else if (kdown & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
                    if (v.theme_sel + 3 < cnt) v.theme_sel += 3;
                    else v.theme_focus_sec = 2;
                }
                if (v.theme_sel != old_sel || (kdown & HidNpadButton_A)) {
                    ov_theme_set(v.theme_sel);
                    ov_ui_settings_save();
                    if (kdown & HidNpadButton_A) {
                        char msg[96];
                        snprintf(msg, sizeof(msg), "Theme saved: %s", ov_theme_name(v.theme_sel));
                        show_toast(&v, msg, ov_rgb(0x7A, 0xC2, 0x83));
                    }
                }
            } else if (v.theme_focus_sec == 1) {
                int old_ly = v.layout_sel;
                int lcnt = ov_layout_count();
                if (kdown & (HidNpadButton_Left | HidNpadButton_StickLLeft)) {
                    v.theme_focus_sec = 0;
                } else if (kdown & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
                    if (v.layout_sel > 0) v.layout_sel--;
                } else if (kdown & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
                    if (v.layout_sel + 1 < lcnt) v.layout_sel++;
                    else v.theme_focus_sec = 2;
                }
                if (v.layout_sel != old_ly || (kdown & HidNpadButton_A)) {
                    ov_layout_set((OvUiLayout)v.layout_sel);
                    ov_ui_settings_save();
                    if (kdown & HidNpadButton_A) {
                        char msg[96];
                        snprintf(msg, sizeof(msg), "Layout saved: %s", ov_layout_name(v.layout_sel));
                        show_toast(&v, msg, ov_rgb(0x6F, 0xA8, 0x9B));
                    }
                }
            } else {
                int old_bgm = v.bgm_sel;
                if (kdown & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
                    v.theme_focus_sec = 0;
                } else if (kdown & (HidNpadButton_Left | HidNpadButton_StickLLeft)) {
                    if (v.bgm_sel > 0) v.bgm_sel--;
                } else if (kdown & (HidNpadButton_Right | HidNpadButton_StickLRight)) {
                    if (v.bgm_sel + 1 < OV_BGM_COUNT) v.bgm_sel++;
                }
                if (v.bgm_sel != old_bgm || (kdown & HidNpadButton_A)) {
                    ov_audio_set_track(v.bgm_sel);
                    ov_ui_settings_save();
                    if (kdown & HidNpadButton_A) {
                        char msg[96];
                        snprintf(msg, sizeof(msg), "Music saved: %s", ov_audio_track_name(v.bgm_sel));
                        show_toast(&v, msg, ov_rgb(0x7A, 0xC2, 0x83));
                    }
                }
            }
        } else if (v.tab == V2_TAB_LOG) {
            if (kdown & HidNpadButton_X) {
                char spath[220] = "", smsg[260] = "";
                bool ok = ov_nup_save_log(spath, sizeof(spath), smsg, sizeof(smsg));
                show_toast(&v, smsg, ok ? ov_rgb(0x7A, 0xC2, 0x83) : ov_rgb(0xD9, 0x6B, 0x6B));
            } else if (kdown & HidNpadButton_Y) {
                open_incomplete_view(&v);
            }
        }

        pump_visible_icons(&v);
        render_frame();
    }

    usb_stop(&v);
    ov_mtp_stop(&v.fs);
    ov_cover_free_preview(&v.cover);
    ov_icons_shutdown();
    ov_nup_exit();
    ov_fs_exit(&v.fs);
    ov_antisleep_restore();
    ov_audio_stop();
    ov_gfx_shutdown();
    framebufferClose(&fb);
    return 0;
}
