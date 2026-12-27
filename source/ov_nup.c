// OunceVault v2B — NAND .nup Scanner & HOME (System Memory) Installer Bridge
// Uses SeedSwap v1.13.0 engine (GPL-2.0-only, see seedswap_engine/LICENSE-SeedSwap-GPLv2).
#include "ov_nup.h"
#include "ov_safety.h"
#include "ov_types.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef __SWITCH__
#include <switch.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "platform.h"
#include "util.h"
#include "model.h"
#include "convert.h"
#include "nup.h"
#include "nupkg.h"
#include "nup_home.h"
#include "home.h"
#include "home_prebuild.h"
#include "sigcmd.h"

extern void ov_ss_reset_cancel(void);

static bool g_ss_inited = false;
static OvNupProgressFn g_prog_cb = NULL;
static void *g_prog_ctx = NULL;

static bool ss_progress_bridge(float frac, const char *text) {
    if (g_prog_cb) return g_prog_cb(g_prog_ctx, frac, text ? text : "");
    return true;
}

static int nup_vfs_read(void *user, uint64_t off, void *buf, size_t n) {
    VfsFile *f = (VfsFile *)user;
    size_t got = 0;
    if (vfs_read(f, (int64_t)off, buf, n, &got) != 0 || got != n) return -1;
    return 0;
}

bool ov_nup_is_nup_name(const char *name) {
    if (!name) return false;
    const char *dot = strrchr(name, '.');
    return dot && strcasecmp(dot, ".nup") == 0;
}

static void find_keys_path(char *out, size_t outn) {
    out[0] = 0;
    char own[96];
    snprintf(own, sizeof(own), "%s/prod.keys", SS_ROOT);
    const char *cands[] = { "/switch/prod.keys", own };
    for (int i = 0; i < 2; i++) {
        bool d = false;
        if (vfs_stat(VFS_SD, cands[i], &d, NULL) == 0 && !d) {
            snprintf(out, outn, "%s", cands[i]);
            return;
        }
    }
}

static void refresh_sig_and_home_ready(OvNupState *st) {
    SigSource src = plat_signature_source();
    bool plugin_on_sd = (vfs_stat(VFS_SD, SIGCMD_PLUGIN_FILE, NULL, NULL) == 0);
    switch (src) {
    case SIGSRC_HEN:
        st->sig_status = OV_SIG_READY;
        snprintf(st->sig_label, sizeof(st->sig_label), "kaiHEN sigpatches: ACTIVE");
        break;
    case SIGSRC_PLUGIN:
        st->sig_status = OV_SIG_READY;
        snprintf(st->sig_label, sizeof(st->sig_label), "seedswap-sig v1.13.0: ACTIVE");
        break;
    case SIGSRC_PLUGIN_OUTDATED:
        st->sig_status = OV_SIG_OUTDATED;
        snprintf(st->sig_label, sizeof(st->sig_label), "seedswap-sig OUTDATED (press ZL)");
        break;
    case SIGSRC_PLUGIN_OLD_HEN:
    case SIGSRC_PLUGIN_NO_FS:
        st->sig_status = OV_SIG_OLD_HEN;
        snprintf(st->sig_label, sizeof(st->sig_label), "kaiHEN plugin needs newer kaiHEN");
        break;
    case SIGSRC_NONE:
    default:
        if (plugin_on_sd) {
            st->sig_status = OV_SIG_NEED_RESTART;
            snprintf(st->sig_label, sizeof(st->sig_label), "sig plugin deployed — relaunch kaiHEN once");
        } else {
            st->sig_status = OV_SIG_NEED_DEPLOY;
            snprintf(st->sig_label, sizeof(st->sig_label), "sig plugin not deployed (press ZL)");
        }
        break;
    }

    int64_t free_b = -1;
    char err[160] = "";
    st->nand_home_ready = home_where_ready(HOME_NAND, &free_b, err, sizeof(err));
    st->nand_home_free = free_b > 0 ? (uint64_t)free_b : 0;
}

bool ov_nup_init(OvNupState *st) {
    memset(st, 0, sizeof(*st));
    if (!g_ss_inited) {
        if (!plat_init()) {
            st->engine_ready = false;
            snprintf(st->sig_label, sizeof(st->sig_label), "Engine init failed (SD?)");
            return false;
        }
        ss_paths_init();
        home_prebuild_cleanup_orphans();
        g_ss_inited = true;
    }
    st->engine_ready = true;
    refresh_sig_and_home_ready(st);
    return true;
}

void ov_nup_exit(void) {
    if (g_ss_inited) {
        plat_exit();
        g_ss_inited = false;
    }
}

static bool has_path(const OvNupState *st, const char *path) {
    for (int i = 0; i < st->count; i++) {
        if (strcasecmp(st->items[i].path, path) == 0) return true;
    }
    return false;
}

static bool extract_split_nup_base(const char *name, char *base_out, size_t outn) {
    // Detect foo.nup.00 / foo.nup.001 / foo.nup.part1
    for (const char *p = name; *p; p++) {
        if (strncasecmp(p, ".nup.", 5) != 0) continue;
        const char *after = p + 5;
        if (isdigit((unsigned char)*after) || strncasecmp(after, "part", 4) == 0) {
            size_t len = (size_t)(p + 4 - name);
            if (len > 0 && len < outn) {
                memcpy(base_out, name, len);
                base_out[len] = 0;
                return true;
            }
        }
    }
    return false;
}

static void probe_nup_item(OvNupItem *it) {
    bool is_dir = false;
    int64_t total_sz = 0;
    if (vfs_stat(VFS_SD, it->path, &is_dir, &total_sz) != 0 || is_dir || total_sz <= 0) {
        it->valid = false;
        snprintf(it->note, sizeof(it->note), "Cannot read .nup (%s)", vfs_last_error());
        return;
    }
    it->size = (uint64_t)total_sz;
    it->est_nand_bytes = it->size;

    VfsFile *f = vfs_open(VFS_SD, it->path, false);
    if (!f) {
        it->valid = false;
        snprintf(it->note, sizeof(it->note), "Open failed (%s)", vfs_last_error());
        return;
    }
    char err[160] = "";
    Nup *nup = nup_open(nup_vfs_read, f, (uint64_t)total_sz, err, sizeof(err));
    if (!nup) {
        vfs_close(f);
        it->valid = false;
        snprintf(it->note, sizeof(it->note), "%.120s", err[0] ? err : "Invalid .nup header");
        return;
    }

    it->valid = true;
    nup_name(nup, it->name, sizeof(it->name));
    if (!it->name[0]) snprintf(it->name, sizeof(it->name), "%.127s", it->filename);
    nup_publisher(nup, it->publisher, sizeof(it->publisher));
    nup_display_version(nup, it->version, sizeof(it->version));
    const NupTitle *base = nup_base(nup);
    const NupTitle *newest = nup_newest(nup);
    if (base) it->title_id = base->title_id & ~0xFFFull;
    else if (newest) it->title_id = newest->title_id & ~0xFFFull;
    it->addons = nup_addon_count(nup);

    if (newest) {
        uint64_t rsz = 0, csz = 0;
        if (nup_romfs_size(nup, newest, &rsz, err, sizeof(err)) &&
            nup_exefs_image_capacity(nup, newest, &csz, err, sizeof(err)) && rsz > 0) {
            it->est_nand_bytes = home_prebuild_need(rsz, home_prebuild_code_room(csz));
        }
    }
    if (it->addons > 0) {
        snprintf(it->note, sizeof(it->note), "Bundled DLC (%d) — direct stream not supported", it->addons);
    }
    nup_close(nup);
    vfs_close(f);
}

static void scan_dir_rec(OvNupState *st, const char *dir_path, const char *rel_prefix, int depth) {
    if (depth > 4 || st->count >= OV_MAX_NUPS) return;
    VfsEntry *ents = NULL;
    int n = 0;
    if (vfs_list(VFS_SD, dir_path, &ents, &n) != 0 || !ents) return;

    for (int i = 0; i < n && st->count < OV_MAX_NUPS; i++) {
        const char *name = ents[i].name;
        if (!name[0] || name[0] == '.') continue;

        char full[512], rel[256];
        snprintf(full, sizeof(full), "%s/%s", dir_path, name);
        if (rel_prefix && rel_prefix[0]) snprintf(rel, sizeof(rel), "%s/%s", rel_prefix, name);
        else snprintf(rel, sizeof(rel), "%s", name);

        if (ents[i].is_dir) {
            // Check if this directory is a split .nup folder (e.g. Game.nup/00)
            if (ov_nup_is_nup_name(name)) {
                char p00[540];
                snprintf(p00, sizeof(p00), "%s/00", full);
                bool d00 = false;
                if (vfs_stat(VFS_SD, p00, &d00, NULL) == 0 && !d00) {
                    if (!has_path(st, full)) {
                        OvNupItem *it = &st->items[st->count++];
                        memset(it, 0, sizeof(*it));
                        snprintf(it->path, sizeof(it->path), "%.511s", full);
                        snprintf(it->rel_path, sizeof(it->rel_path), "%.255s", rel);
                        snprintf(it->filename, sizeof(it->filename), "%.159s", name);
                        snprintf(it->name, sizeof(it->name), "%.127s", name);
                        it->is_split = true;
                        probe_nup_item(it);
                    }
                    continue;
                }
            }
            scan_dir_rec(st, full, rel, depth + 1);
        } else {
            if (ov_nup_is_nup_name(name)) {
                if (!has_path(st, full)) {
                    OvNupItem *it = &st->items[st->count++];
                    memset(it, 0, sizeof(*it));
                    snprintf(it->path, sizeof(it->path), "%.511s", full);
                    snprintf(it->rel_path, sizeof(it->rel_path), "%.255s", rel);
                    snprintf(it->filename, sizeof(it->filename), "%.159s", name);
                    snprintf(it->name, sizeof(it->name), "%.127s", name);
                    it->is_split = false;
                    probe_nup_item(it);
                }
            } else {
                char split_base[160];
                if (extract_split_nup_base(name, split_base, sizeof(split_base))) {
                    char base_full[512], base_rel[256];
                    snprintf(base_full, sizeof(base_full), "%s/%s", dir_path, split_base);
                    if (rel_prefix && rel_prefix[0]) snprintf(base_rel, sizeof(base_rel), "%s/%s", rel_prefix, split_base);
                    else snprintf(base_rel, sizeof(base_rel), "%s", split_base);
                    if (!has_path(st, base_full)) {
                        OvNupItem *it = &st->items[st->count++];
                        memset(it, 0, sizeof(*it));
                        snprintf(it->path, sizeof(it->path), "%.511s", base_full);
                        snprintf(it->rel_path, sizeof(it->rel_path), "%.255s", base_rel);
                        snprintf(it->filename, sizeof(it->filename), "%.159s", split_base);
                        snprintf(it->name, sizeof(it->name), "%.127s", split_base);
                        it->is_split = true;
                        probe_nup_item(it);
                    }
                }
            }
        }
    }
    free(ents);
}

static int cmp_nup(const void *a, const void *b) {
    const OvNupItem *x = (const OvNupItem *)a;
    const OvNupItem *y = (const OvNupItem *)b;
    return strcasecmp(x->name, y->name);
}

void ov_nup_scan(OvNupState *st, bool user_mounted) {
    st->count = 0;
    st->home_count = 0;
    st->scanned = true;
    if (!g_ss_inited) {
        if (!ov_nup_init(st)) return;
    }

    refresh_sig_and_home_ready(st);

    // 1. List HOME-installed titles
    HomeInstall *hlist = NULL;
    int hcap = 0;
    int hn = home_list(&hlist, &hcap);
    for (int i = 0; i < hn && st->home_count < OV_MAX_HOME; i++) {
        OvHomeTitle *ht = &st->home[st->home_count++];
        memset(ht, 0, sizeof(*ht));
        ht->app_id = hlist[i].app_id;
        ht->version = hlist[i].version;
        snprintf(ht->name, sizeof(ht->name), "%.127s", hlist[i].name[0] ? hlist[i].name : "Unknown Title");
        snprintf(ht->display_version, sizeof(ht->display_version), "%.31s", hlist[i].display_version);
        ht->bytes = hlist[i].bytes > 0 ? (uint64_t)hlist[i].bytes : 0;
        ht->on_nand = (hlist[i].where == HOME_NAND);
        ht->complete = hlist[i].complete;
        ht->dlc = hlist[i].dlc;
    }
    free(hlist);

    // 2. Recursively scan user:/project_spider/ for .nup dumps
    if (user_mounted) {
        scan_dir_rec(st, OV_SAFE_ZONE_ROOT, "", 0);
        if (st->count > 1) qsort(st->items, (size_t)st->count, sizeof(OvNupItem), cmp_nup);
        for (int i = 0; i < st->count; i++) {
            for (int j = 0; j < st->home_count; j++) {
                if (st->items[i].title_id && st->items[i].title_id == st->home[j].app_id) {
                    st->items[i].already_on_home = true;
                    break;
                }
            }
        }
    }
}

bool ov_nup_deploy_plugin(OvNupState *st, char *msg, size_t msgn) {
    if (!g_ss_inited) {
        snprintf(msg, msgn, "Installer engine is not initialized.");
        return false;
    }
    int r = plat_signature_plugin_install();
    refresh_sig_and_home_ready(st);
    if (r < 0) {
        snprintf(msg, msgn, "Failed to write %s (%s).", SIGCMD_PLUGIN_FILE, vfs_last_error());
        return false;
    }
    if (r == 0) {
        snprintf(msg, msgn, "seedswap-sig v1.13.0 is already up to date on SD:%s.", SIGCMD_PLUGIN_FILE);
    } else {
        snprintf(msg, msgn, "Deployed seedswap-sig v1.13.0 to SD:%s. Reboot / relaunch kaiHEN once!", SIGCMD_PLUGIN_FILE);
    }
    return true;
}

bool ov_nup_install_path_to_home(OvNupState *st, const char *nup_path,
                                 OvNupProgressFn cb, void *ctx,
                                 bool *out_need_restart,
                                 char *out_msg, size_t msgn) {
    if (out_need_restart) *out_need_restart = false;
    if (!g_ss_inited || !nup_path || !nup_path[0]) {
        snprintf(out_msg, msgn, "Installer engine not ready or empty .nup path.");
        return false;
    }

    ov_ss_reset_cancel();
    g_prog_cb = cb;
    g_prog_ctx = ctx;

    // Ensure kaiHEN sig plugin v1.13.0 is deployed on SD (small ~30KB file, fixes 2002-4058)
    SigSource before_sig = plat_signature_source();
    int put = plat_signature_plugin_install();
    if (put > 0 && before_sig != SIGSRC_HEN) {
        if (out_need_restart) *out_need_restart = true;
    } else if (before_sig == SIGSRC_NONE || before_sig == SIGSRC_PLUGIN_OUTDATED) {
        if (out_need_restart) *out_need_restart = true;
    }

    home_prebuild_cleanup_orphans();

    Library lib;
    memset(&lib, 0, sizeof(lib));
    lib_load(&lib);

    char keys_path[96];
    find_keys_path(keys_path, sizeof(keys_path));

    ConvertPlan plan;
    memset(&plan, 0, sizeof(plan));
    char err[400] = "";
    bool ok = false;

    if (!convert_plan(&lib, nup_path, NULL, keys_path, &plan, err, sizeof(err))) {
        snprintf(out_msg, msgn, "%.390s", err[0] ? err : "Failed to plan .nup install.");
        goto done;
    }

    if (plan.count == 1 && plan.programs[0].library < 0) {
        // Clean any stale leftover work dir from an aborted earlier run so nup_home_can succeeds
        char wdir[SS_PATH_MAX + 32];
        snprintf(wdir, sizeof(wdir), "%s/%016llx", GAMES_DIR, (unsigned long long)plan.programs[0].program_id);
        if (vfs_stat(VFS_SD, wdir, NULL, NULL) == 0) {
            vfs_rmtree(VFS_SD, wdir);
        }
    }

    if (!nup_home_can(&plan)) {
        if (plan.addons > 0) {
            snprintf(out_msg, msgn, "This .nup bundles %d DLC add-on(s); direct zero-SD streaming only supports base/update .nup files.", plan.addons);
        } else if (plan.count != 1) {
            snprintf(out_msg, msgn, "This .nup has %d programs; direct HOME streaming supports single-program .nup files.", plan.count);
        } else {
            snprintf(out_msg, msgn, "Cannot direct-stream this .nup to HOME (already in SeedSwap library or missing RomFS/ExeFS).");
        }
        goto done;
    }

    // Check System Memory (NAND) free space BEFORE writing anything
    int64_t free_b = -1;
    if (!home_where_ready(HOME_NAND, &free_b, err, sizeof(err))) {
        snprintf(out_msg, msgn, "%.390s", err);
        goto done;
    }
    uint64_t need = nup_home_bytes(&plan);
    if (free_b >= 0 && (uint64_t)free_b < need + HOME_SPARE) {
        char need_s[32], free_s[32];
        fmt_bytes((int64_t)(need + HOME_SPARE), need_s, sizeof(need_s));
        fmt_bytes(free_b, free_s, sizeof(free_s));
        snprintf(out_msg, msgn, "Not enough System Memory (NAND): need %s, have %s free.", need_s, free_s);
        goto done;
    }

    NupHomeStyle style;
    memset(&style, 0, sizeof(style));
    HomeInstall res;
    memset(&res, 0, sizeof(res));

    plat_keep_awake(true);
    ok = nup_home_install(&lib, &plan, HOME_NAND, keys_path, &style, ss_progress_bridge, &res, err, sizeof(err));
    plat_keep_awake(false);

    if (!ok) {
        snprintf(out_msg, msgn, "%.390s", err[0] ? err : "HOME installation failed.");
    } else {
        char sz[32];
        fmt_bytes(res.bytes, sz, sizeof(sz));
        snprintf(out_msg, msgn, "Installed %s (%016llX, %s) to HOME in System Memory (NAND)!",
                 res.name, (unsigned long long)res.app_id, sz);
    }

done:
    lib_free(&lib);
    g_prog_cb = NULL;
    g_prog_ctx = NULL;
    refresh_sig_and_home_ready(st);
    return ok;
}

bool ov_nup_install_to_home(OvNupState *st, int item_idx,
                            OvNupProgressFn cb, void *ctx,
                            bool *out_need_restart,
                            char *out_msg, size_t msgn) {
    if (!st || item_idx < 0 || item_idx >= st->count) {
        snprintf(out_msg, msgn, "No .nup selected.");
        return false;
    }
    return ov_nup_install_path_to_home(st, st->items[item_idx].path, cb, ctx, out_need_restart, out_msg, msgn);
}

bool ov_nup_home_remove(OvNupState *st, int home_idx, char *msg, size_t msgn) {
    if (!st || home_idx < 0 || home_idx >= st->home_count) {
        snprintf(msg, msgn, "No HOME title selected.");
        return false;
    }
    char err[320] = "";
    uint64_t app = st->home[home_idx].app_id;
    char name[128];
    snprintf(name, sizeof(name), "%.127s", st->home[home_idx].name);
    if (!home_remove(app, err, sizeof(err))) {
        snprintf(msg, msgn, "%.310s", err[0] ? err : "Failed to remove title from HOME.");
        return false;
    }
    snprintf(msg, msgn, "Removed %s (%016llX) from HOME and freed NAND space.", name, (unsigned long long)app);
    return true;
}

bool ov_nup_home_repair(OvNupState *st, int home_idx, char *msg, size_t msgn) {
    if (!st || home_idx < 0 || home_idx >= st->home_count) {
        snprintf(msg, msgn, "No HOME title selected.");
        return false;
    }
    char err[320] = "";
    uint64_t app = st->home[home_idx].app_id;
    char name[128];
    snprintf(name, sizeof(name), "%.127s", st->home[home_idx].name);
    if (!home_repair_record(app, err, sizeof(err))) {
        snprintf(msg, msgn, "%.310s", err[0] ? err : "Failed to repair HOME record.");
        return false;
    }
    snprintf(msg, msgn, "Repaired HOME record for %s (%016llX).", name, (unsigned long long)app);
    return true;
}

static bool rmtree_safe(const char *path) {
    DIR *d = opendir(path);
    if (!d) return unlink(path) == 0;
    struct dirent *de;
    bool ok = true;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char child[512];
        snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
        struct stat sb;
        if (stat(child, &sb) == 0 && S_ISDIR(sb.st_mode)) ok &= rmtree_safe(child);
        else ok &= (unlink(child) == 0);
    }
    closedir(d);
    return ok && rmdir(path) == 0;
}

bool ov_nup_delete_source(const char *nup_path, char *err, size_t errn) {
    if (!nup_path || !ov_can_delete_path(nup_path)) {
        snprintf(err, errn, "Refused: path is outside user:/project_spider/ safe zone.");
        return false;
    }
    struct stat sb;
    if (stat(nup_path, &sb) == 0) {
        bool ok = S_ISDIR(sb.st_mode) ? rmtree_safe(nup_path) : (unlink(nup_path) == 0);
        if (!ok) {
            snprintf(err, errn, "Could not delete %s.", nup_path);
            return false;
        }
        return true;
    }
    // Check split sibling parts (.00, .01, ...)
    bool any = false;
    for (int i = 0; i < 64; i++) {
        char part[540];
        snprintf(part, sizeof(part), "%s.%02d", nup_path, i);
        if (unlink(part) == 0) any = true;
        else break;
    }
    if (!any) {
        snprintf(err, errn, "Source .nup not found at %s.", nup_path);
        return false;
    }
    return true;
}

#else
// Host PC preview stubs
bool ov_nup_is_nup_name(const char *name) {
    if (!name) return false;
    const char *dot = strrchr(name, '.');
    return dot && strcasecmp(dot, ".nup") == 0;
}
bool ov_nup_init(OvNupState *st) { memset(st, 0, sizeof(*st)); st->engine_ready = true; return true; }
void ov_nup_exit(void) {}
void ov_nup_scan(OvNupState *st, bool user_mounted) { (void)st; (void)user_mounted; }
bool ov_nup_deploy_plugin(OvNupState *st, char *msg, size_t msgn) { (void)st; snprintf(msg, msgn, "Host preview"); return true; }
bool ov_nup_install_to_home(OvNupState *st, int idx, OvNupProgressFn cb, void *ctx, bool *nr, char *m, size_t mn) {
    (void)st; (void)idx; (void)cb; (void)ctx; if (nr) *nr = false; snprintf(m, mn, "Host preview"); return true;
}
bool ov_nup_install_path_to_home(OvNupState *st, const char *p, OvNupProgressFn cb, void *ctx, bool *nr, char *m, size_t mn) {
    (void)st; (void)p; (void)cb; (void)ctx; if (nr) *nr = false; snprintf(m, mn, "Host preview"); return true;
}
bool ov_nup_home_remove(OvNupState *st, int idx, char *m, size_t mn) { (void)st; (void)idx; snprintf(m, mn, "Host preview"); return true; }
bool ov_nup_home_repair(OvNupState *st, int idx, char *m, size_t mn) { (void)st; (void)idx; snprintf(m, mn, "Host preview"); return true; }
bool ov_nup_delete_source(const char *p, char *e, size_t en) { (void)p; snprintf(e, en, "Host preview"); return true; }
#endif
