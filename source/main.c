#include "ov_fs.h"
#include "ov_gfx.h"
#include "ov_mtp.h"
#include "ov_safety.h"
#include "ov_ui.h"
#include "ov_v2.h"
#include <switch.h>
#include <stdarg.h>
#include <stdio.h>
#include <strings.h>
#include <string.h>
#include <sys/stat.h>

extern void ov_ss_set_pad(PadState *pad);

static Framebuffer *g_fb;
static PadState    *g_pad;
static V2State     *g_v;

static void show_toast(V2State *v, const char *msg, uint32_t accent) {
    snprintf(v->toast.text, sizeof(v->toast.text), "%s", msg);
    v->toast.accent_color = accent;
    v->toast.frames_left = 200;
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

static void switch_tab(V2State *v, int dir) {
    V2Tab old = v->tab;
    v->tab = (V2Tab)(((int)v->tab + dir + V2_TAB_COUNT) % V2_TAB_COUNT);
    if (old == V2_TAB_USB && v->tab != V2_TAB_USB) usb_stop(v);
    if (v->tab == V2_TAB_USB) usb_start(v);
    if (v->tab == V2_TAB_NUP) {
        ov_nup_scan(&v->nup, v->fs.user_info.mounted);
        clamp_list(v->nup.count, &v->nup_sel, &v->nup_scroll, 6);
        clamp_list(v->nup.home_count, &v->home_sel, &v->home_scroll, 6);
    }
    if (v->tab == V2_TAB_LAUNCHER) ov_apps_scan(&v->apps, v->fs.user_info.mounted);
    if (v->tab == V2_TAB_FORWARDERS) ov_fwd_scan(&v->fwd);
    if (v->tab == V2_TAB_FILES) refresh_all(v);
    ov_fs_refresh_space(&v->fs);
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
    if (padGetButtonsDown(g_pad) & HidNpadButton_B) { v->prog_cancel = true; return false; }
    return appletMainLoop();
}

static void fwd_progress(void *ctx, int pct, const char *stage) {
    (void)ctx;
    V2State *v = g_v;
    v->prog_pct = pct;
    snprintf(v->prog_stage, sizeof(v->prog_stage), "%s", stage ? stage : "");
    padUpdate(g_pad);
    render_frame();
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
    if (padGetButtonsDown(g_pad) & HidNpadButton_B) return false;
    return appletMainLoop();
}

// ---------- actions ----------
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
    if (armTicksToNs(now - g_nup_last_render) >= 50000000ULL || frac >= 0.99f) {
        g_nup_last_render = now;
        padUpdate(g_pad);
        render_frame();
        if (padGetButtonsDown(g_pad) & HidNpadButton_B) {
            v->prog_cancel = true;
            return false;
        }
    }
    return appletMainLoop();
}

static void prepare_nup_confirm_from_item(V2State *v, const OvNupItem *it) {
    snprintf(v->pending_nup_path, sizeof(v->pending_nup_path), "%.511s", it->path);
    snprintf(v->pending_nup_name, sizeof(v->pending_nup_name), "%.127s", it->name);
    v->pending_nup_tid = it->title_id;
    v->pending_nup_size = it->size;
    v->pending_nup_need = it->est_nand_bytes ? it->est_nand_bytes : it->size;
    v->modal = V2_MODAL_CONFIRM_NUP_INSTALL;
}

static void do_nup_install(V2State *v) {
    snprintf(v->prog_title, sizeof(v->prog_title), "Installing .nup to HOME (System Memory)");
    snprintf(v->prog_file, sizeof(v->prog_file), "%.255s", v->pending_nup_name);
    snprintf(v->prog_stage, sizeof(v->prog_stage), "Preparing direct NAND -> HOME stream...");
    v->prog_done = 0;
    v->prog_total = 0;
    v->prog_pct = 0;
    v->prog_speed = 0;
    v->prog_cancel = false;
    v->modal = V2_MODAL_PROGRESS;
    g_nup_last_render = 0;
    render_frame();

    bool need_restart = false;
    char msg[400] = "";
    bool ok = ov_nup_install_path_to_home(&v->nup, v->pending_nup_path, nup_progress_pump, NULL,
                                          &need_restart, msg, sizeof(msg));
    v->modal = V2_MODAL_NONE;
    ov_fs_refresh_space(&v->fs);
    ov_nup_scan(&v->nup, v->fs.user_info.mounted);
    clamp_list(v->nup.count, &v->nup_sel, &v->nup_scroll, 6);
    clamp_list(v->nup.home_count, &v->home_sel, &v->home_scroll, 6);

    if (ok) {
        v->post_nup_need_restart = need_restart;
        snprintf(v->post_nup_msg, sizeof(v->post_nup_msg), "%.399s", msg);
        v->modal = V2_MODAL_POST_NUP_INSTALL;
    } else {
        info_reset(v, v->prog_cancel ? "Install cancelled" : "HOME install failed", !v->prog_cancel);
        info_add(v, "%.175s", msg[0] ? msg : "Unknown error");
        info_add(v, "Source: %.165s", v->pending_nup_path);
        v->modal = V2_MODAL_INFO;
    }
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
    v->prog_done = 0; v->prog_total = a->size ? a->size : 1; v->prog_speed = 0; v->prog_cancel = false;
    v->modal = V2_MODAL_PROGRESS;
    PumpT p = { armGetSystemTick() };
    char err[200];
    bool ok = ov_stage_run_slot(a->path, copy_pump, &p, err, sizeof(err));
    v->modal = V2_MODAL_NONE;
    if (!ok) {
        if (v->prog_cancel) show_toast(v, "Launch cancelled", ov_rgb(245, 158, 11));
        else {
            info_reset(v, "Launch failed", true);
            info_add(v, "%s", err);
            info_add(v, "%s", a->path);
            v->modal = V2_MODAL_INFO;
        }
        return;
    }
    envSetNextLoad(OV_RUN_SLOT, "\"" OV_RUN_SLOT "\"");
    g_launch_requested = true;
}

static void do_build(V2State *v) {
    if (v->fwd.count <= 0) return;
    snprintf(v->prog_title, sizeof(v->prog_title), "Building Switch 2 forwarder .nsp");
    snprintf(v->prog_file, sizeof(v->prog_file), "%s", v->fwd.apps[v->fwd_sel].path);
    v->prog_stage[0] = 0;
    v->prog_done = 0; v->prog_total = 0; v->prog_pct = 0;
    v->modal = V2_MODAL_PROGRESS;
    char out[512], err[300];
    out[0] = 0;
    bool ok = ov_fwd_build(&v->fwd, v->fwd_sel, fwd_progress, NULL, out, sizeof(out), err, sizeof(err));
    v->modal = V2_MODAL_NONE;
    v->fwd_last_ok = ok;
    if (ok) {
        snprintf(v->fwd_last, sizeof(v->fwd_last), "%s", out);
        info_reset(v, "Forwarder .nsp built and verified", false);
        info_add(v, "%s", out);
        info_add(v, "Target .nro: sdmc:%s", v->fwd.apps[v->fwd_sel].sd_path);
        info_add(v, "SHA-256 / IVFC / NSO0 checks passed.");
        info_add(v, "Nothing was installed to HOME. Installing comes in Stage 2B.");
    } else {
        snprintf(v->fwd_last, sizeof(v->fwd_last), "%s", err[0] ? err : "unknown error");
        info_reset(v, "Forwarder build failed", true);
        info_add(v, "%s", err[0] ? err : "unknown error");
    }
    v->modal = V2_MODAL_INFO;
    ov_fs_refresh_space(&v->fs);
}

static bool at_files_root(const AppState *st) {
    const char *cur = st->cur_path[st->active_tab];
    if (st->active_tab == TAB_USER) return strcmp(cur, OV_SAFE_ZONE_ROOT) == 0 || strcmp(cur, "user:/") == 0;
    return strcmp(cur, "sdmc:/switch") == 0 || strcmp(cur, "sdmc:/") == 0;
}

static void files_action(V2State *v, u64 kdown) {
    AppState *st = &v->fs;
    if (kdown & HidNpadButton_ZL) {
        if (st->active_tab != TAB_USER) { st->active_tab = TAB_USER; refresh_all(v); }
    } else if (kdown & HidNpadButton_ZR) {
        if (st->active_tab != TAB_SD) { st->active_tab = TAB_SD; refresh_all(v); }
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
                if (st->active_tab == TAB_USER && ov_nup_is_nup_name(e->name) && ov_can_delete_path(full)) {
                    snprintf(v->pending_nup_path, sizeof(v->pending_nup_path), "%.511s", full);
                    snprintf(v->pending_nup_name, sizeof(v->pending_nup_name), "%.127s", e->name);
                    v->pending_nup_tid = 0;
                    v->pending_nup_size = e->size;
                    v->pending_nup_need = e->size;
                    v->modal = V2_MODAL_CONFIRM_NUP_INSTALL;
                    return;
                }
                if (l > 4 && strcasecmp(e->name + l - 4, ".nro") == 0) {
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

    if (kdown & HidNpadButton_X) {
        if (st->active_tab != TAB_SD) {
            show_toast(v, "Switch to SD CARD (ZR) to copy files into user:/project_spider/", ov_rgb(56, 189, 248));
        } else if (!st->user_info.mounted) {
            show_toast(v, "USER partition is not mounted!", ov_rgb(244, 63, 94));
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
                show_toast(v, msg, ov_rgb(16, 185, 129));
            } else if (st->progress.cancel_requested) {
                show_toast(v, "Copy cancelled", ov_rgb(245, 158, 11));
            } else {
                show_toast(v, "Copy failed (check free space)", ov_rgb(244, 63, 94));
            }
            refresh_all(v);
        }
    }

    if (kdown & HidNpadButton_Y) {
        if (st->entry_count > 0 && st->selected < st->entry_count) {
            const FileEntry *e = &st->entries[st->selected];
            char full[OV_MAX_PATH];
            ov_join_path(st->cur_path[st->active_tab], e->name, full, sizeof(full));
            if (!ov_can_delete_path(full)) {
                show_toast(v, "READ-ONLY: Protected NAND path cannot be deleted!", ov_rgb(245, 158, 11));
            } else {
                snprintf(st->confirm_target_path, OV_MAX_PATH, "%s", full);
                snprintf(st->confirm_target_name, sizeof(st->confirm_target_name), "%s", e->name);
                st->confirm_target_is_dir = e->is_dir;
                v->modal = V2_MODAL_CONFIRM_DELETE;
            }
        }
    }
}

int main(int argc, char *argv[]) {
    (void)argc; (void)argv;

    NWindow *win = nwindowGetDefault();
    Framebuffer fb;
    Result rc = framebufferCreate(&fb, win, OV_SCREEN_W, OV_SCREEN_H, PIXEL_FORMAT_RGBA_8888, 2);
    if (R_FAILED(rc)) return 0;
    rc = framebufferMakeLinear(&fb);
    if (R_FAILED(rc)) { framebufferClose(&fb); return 0; }
    if (!ov_gfx_init()) { framebufferClose(&fb); return 0; }

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);

    static V2State v;
    memset(&v, 0, sizeof(v));
    g_fb = &fb; g_pad = &pad; g_v = &v;

    v.fs.active_tab = TAB_USER;
    ov_fs_init(&v.fs);
    // Files tab roots: user:/project_spider and sdmc:/switch
    if (v.fs.user_info.mounted) snprintf(v.fs.cur_path[TAB_USER], OV_MAX_PATH, "%s", OV_SAFE_ZONE_ROOT);
    {
        struct stat sb;
        if (stat("sdmc:/switch", &sb) == 0 && S_ISDIR(sb.st_mode))
            snprintf(v.fs.cur_path[TAB_SD], OV_MAX_PATH, "sdmc:/switch");
    }
    files_list(&v);
    ov_ss_set_pad(&pad);
    ov_nup_init(&v.nup);
    ov_apps_scan(&v.apps, v.fs.user_info.mounted);
    v.nextload_supported = envHasNextLoad();
    v.tab = V2_TAB_USB;
    usb_start(&v);

    int repeat_dir = 0, repeat_timer = 0;

    while (appletMainLoop()) {
        v.frame_counter++;
        if (v.toast.frames_left > 0) v.toast.frames_left--;
        padUpdate(&pad);
        u64 kdown = padGetButtonsDown(&pad);
        u64 kheld = padGetButtons(&pad);

        if (v.tab == V2_TAB_USB && v.usb_running) ov_mtp_sync_ui(&v.fs);

        if (kdown & HidNpadButton_Plus) break;

        // ---- modals ----
        if (v.modal == V2_MODAL_INFO) {
            if (kdown & (HidNpadButton_A | HidNpadButton_B)) v.modal = V2_MODAL_NONE;
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_CONFIRM_DELETE) {
            if (kdown & HidNpadButton_B) v.modal = V2_MODAL_NONE;
            else if (kdown & HidNpadButton_A) {
                if (ov_fs_delete_safe(v.fs.confirm_target_path)) {
                    show_toast(&v, "Deleted successfully", ov_rgb(16, 185, 129));
                    refresh_all(&v);
                } else {
                    show_toast(&v, "Delete blocked or failed!", ov_rgb(244, 63, 94));
                }
                v.modal = V2_MODAL_NONE;
            }
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_CONFIRM_LAUNCH) {
            if (kdown & HidNpadButton_B) v.modal = V2_MODAL_NONE;
            else if (kdown & HidNpadButton_A) {
                v.modal = V2_MODAL_NONE;
                do_launch(&v);
                if (g_launch_requested) break;
            }
            render_frame();
            continue;
        }

        if (v.modal == V2_MODAL_CONFIRM_NUP_INSTALL) {
            if (kdown & HidNpadButton_B) v.modal = V2_MODAL_NONE;
            else if (kdown & HidNpadButton_A) {
                v.modal = V2_MODAL_NONE;
                do_nup_install(&v);
            }
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_POST_NUP_INSTALL) {
            if (kdown & (HidNpadButton_A | HidNpadButton_B)) {
                v.modal = V2_MODAL_NONE;
            } else if (kdown & HidNpadButton_Y) {
                char derr[160] = "";
                if (ov_nup_delete_source(v.pending_nup_path, derr, sizeof(derr))) {
                    show_toast(&v, "Source .nup deleted - NAND space freed!", ov_rgb(16, 185, 129));
                    ov_fs_refresh_space(&v.fs);
                    ov_nup_scan(&v.nup, v.fs.user_info.mounted);
                    clamp_list(v.nup.count, &v.nup_sel, &v.nup_scroll, 6);
                } else {
                    show_toast(&v, derr[0] ? derr : "Delete failed", ov_rgb(244, 63, 94));
                }
                v.modal = V2_MODAL_NONE;
            }
            render_frame();
            continue;
        }
        if (v.modal == V2_MODAL_CONFIRM_HOME_REMOVE) {
            if (kdown & HidNpadButton_B) v.modal = V2_MODAL_NONE;
            else if (kdown & HidNpadButton_A) {
                char rmsg[320] = "";
                bool ok = ov_nup_home_remove(&v.nup, v.home_sel, rmsg, sizeof(rmsg));
                v.modal = V2_MODAL_NONE;
                ov_fs_refresh_space(&v.fs);
                ov_nup_scan(&v.nup, v.fs.user_info.mounted);
                clamp_list(v.nup.home_count, &v.home_sel, &v.home_scroll, 6);
                show_toast(&v, rmsg, ok ? ov_rgb(16, 185, 129) : ov_rgb(244, 63, 94));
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
                if (!v.nup.view_home && v.nup.count > 0) {
                    v.nup_sel = (v.nup_sel + cur_dir + v.nup.count) % v.nup.count;
                    clamp_list(v.nup.count, &v.nup_sel, &v.nup_scroll, 6);
                } else if (v.nup.view_home && v.nup.home_count > 0) {
                    v.home_sel = (v.home_sel + cur_dir + v.nup.home_count) % v.nup.home_count;
                    clamp_list(v.nup.home_count, &v.home_sel, &v.home_scroll, 6);
                }
            } else if (v.tab == V2_TAB_LAUNCHER && v.apps.count > 0) {
                v.app_sel = (v.app_sel + cur_dir + v.apps.count) % v.apps.count;
                clamp_list(v.apps.count, &v.app_sel, &v.app_scroll, 8);
            } else if (v.tab == V2_TAB_FORWARDERS && v.fwd.count > 0) {
                v.fwd_sel = (v.fwd_sel + cur_dir + v.fwd.count) % v.fwd.count;
                clamp_list(v.fwd.count, &v.fwd_sel, &v.fwd_scroll, 8);
            } else if (v.tab == V2_TAB_FILES && v.fs.entry_count > 0) {
                v.fs.selected = (v.fs.selected + cur_dir + v.fs.entry_count) % v.fs.entry_count;
                clamp_list(v.fs.entry_count, &v.fs.selected, &v.fs.scroll_offset, 8);
            }
        }

        // ---- per-tab actions ----
        if (v.tab == V2_TAB_USB) {
            if ((kdown & HidNpadButton_X) && !v.usb_running) usb_start(&v);
        } else if (v.tab == V2_TAB_NUP) {
            if (kdown & HidNpadButton_X) {
                v.nup.view_home = !v.nup.view_home;
            } else if (kdown & HidNpadButton_ZL) {
                char pmsg[240] = "";
                bool ok = ov_nup_deploy_plugin(&v.nup, pmsg, sizeof(pmsg));
                info_reset(&v, ok ? "kaiHEN sig plugin (v1.13.0)" : "Plugin deploy failed", !ok);
                info_add(&v, "%.175s", pmsg);
                v.modal = V2_MODAL_INFO;
            } else if (!v.nup.view_home) {
                if ((kdown & HidNpadButton_A) && v.nup.count > 0 && v.nup_sel < v.nup.count) {
                    const OvNupItem *it = &v.nup.items[v.nup_sel];
                    if (!it->valid) {
                        info_reset(&v, "Invalid .nup file", true);
                        info_add(&v, "%.175s", it->note[0] ? it->note : "Could not parse .nup header.");
                        info_add(&v, "%.175s", it->path);
                        v.modal = V2_MODAL_INFO;
                    } else {
                        prepare_nup_confirm_from_item(&v, it);
                    }
                } else if (kdown & HidNpadButton_Y) {
                    ov_fs_refresh_space(&v.fs);
                    ov_nup_scan(&v.nup, v.fs.user_info.mounted);
                    clamp_list(v.nup.count, &v.nup_sel, &v.nup_scroll, 6);
                    show_toast(&v, "Rescanned NAND user:/project_spider/", ov_rgb(56, 189, 248));
                }
            } else {
                if ((kdown & HidNpadButton_A) && v.nup.home_count > 0 && v.home_sel < v.nup.home_count) {
                    char rmsg[320] = "";
                    bool ok = ov_nup_home_repair(&v.nup, v.home_sel, rmsg, sizeof(rmsg));
                    ov_nup_scan(&v.nup, v.fs.user_info.mounted);
                    show_toast(&v, rmsg, ok ? ov_rgb(16, 185, 129) : ov_rgb(244, 63, 94));
                } else if ((kdown & HidNpadButton_Y) && v.nup.home_count > 0 && v.home_sel < v.nup.home_count) {
                    v.modal = V2_MODAL_CONFIRM_HOME_REMOVE;
                }
            }
        } else if (v.tab == V2_TAB_LAUNCHER) {
            if ((kdown & HidNpadButton_A) && v.apps.count > 0) v.modal = V2_MODAL_CONFIRM_LAUNCH;
            if (kdown & HidNpadButton_X) {
                ov_apps_scan(&v.apps, v.fs.user_info.mounted);
                clamp_list(v.apps.count, &v.app_sel, &v.app_scroll, 8);
                show_toast(&v, "Rescanned " OV_APPS_DIR, ov_rgb(56, 189, 248));
            }
        } else if (v.tab == V2_TAB_FORWARDERS) {
            if ((kdown & HidNpadButton_A) && v.fwd.count > 0) do_build(&v);
            if ((kdown & HidNpadButton_Y) && v.fwd.donor_count > 1) {
                v.fwd.donor_sel = (v.fwd.donor_sel + 1) % v.fwd.donor_count;
            }
            if (kdown & HidNpadButton_X) {
                ov_fwd_scan(&v.fwd);
                clamp_list(v.fwd.count, &v.fwd_sel, &v.fwd_scroll, 8);
                show_toast(&v, "Rescanned sdmc:/switch/", ov_rgb(56, 189, 248));
            }
        } else if (v.tab == V2_TAB_FILES) {
            files_action(&v, kdown);
            clamp_list(v.fs.entry_count, &v.fs.selected, &v.fs.scroll_offset, 8);
        }

        render_frame();
    }

    usb_stop(&v);
    ov_mtp_stop(&v.fs);
    ov_nup_exit();
    ov_fs_exit(&v.fs);
    ov_gfx_shutdown();
    framebufferClose(&fb);
    return 0;
}
