#include "ov_protect.h"
#include <stddef.h>
// OunceVault v2B — NAND Dump (.nup/.nsp/.nsz/.xci/.xcz) Scanner, Preflight, Recovery & HOME Installer Bridge
// Uses SeedSwap v1.13.0 engine (GPL-2.0-only, see seedswap_engine/LICENSE-SeedSwap-GPLv2).
#include "ov_nup.h"
#include "ov_stream_probe.h"
#include "ov_keyscan.h"
#include "ov_safety.h"
#include "ov_types.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

OvDumpFormat ov_nup_format_from_name(const char *name) {
    if (!name) return OV_DUMP_NUP;
    const char *dot = strrchr(name, '.');
    if (!dot) return OV_DUMP_NUP;
    if (strcasecmp(dot, ".nsp") == 0) return OV_DUMP_NSP;
    if (strcasecmp(dot, ".nsz") == 0) return OV_DUMP_NSZ;
    if (strcasecmp(dot, ".xci") == 0) return OV_DUMP_XCI;
    if (strcasecmp(dot, ".xcz") == 0) return OV_DUMP_XCZ;
    return OV_DUMP_NUP;
}

const char *ov_nup_format_label(OvDumpFormat fmt) {
    switch (fmt) {
    case OV_DUMP_NSP: return "NSP";
    case OV_DUMP_NSZ: return "NSZ";
    case OV_DUMP_XCI: return "XCI";
    case OV_DUMP_XCZ: return "XCZ";
    case OV_DUMP_NUP:
    default:          return "NUP";
    }
}

static void pf_add_warn(OvPreflight *pf, const char *msg) {
    if (!pf || !msg || !msg[0] || pf->warn_count >= 5) return;
    snprintf(pf->warns[pf->warn_count++], sizeof(pf->warns[0]), "%.147s", msg);
}

static void pf_set_content_type(OvPreflight *pf) {
    if (pf->has_base && pf->has_update && pf->has_dlc)
        snprintf(pf->content_type, sizeof(pf->content_type), "Base + Update + DLC");
    else if (pf->has_base && pf->has_update)
        snprintf(pf->content_type, sizeof(pf->content_type), "Base + Update");
    else if (pf->has_base && pf->has_dlc)
        snprintf(pf->content_type, sizeof(pf->content_type), "Base + DLC");
    else if (pf->has_base)
        snprintf(pf->content_type, sizeof(pf->content_type), "Base Game");
    else if (pf->has_update && pf->has_dlc)
        snprintf(pf->content_type, sizeof(pf->content_type), "Update + DLC");
    else if (pf->has_update)
        snprintf(pf->content_type, sizeof(pf->content_type), "Update Only");
    else if (pf->has_dlc)
        snprintf(pf->content_type, sizeof(pf->content_type), "DLC Only");
    else
        snprintf(pf->content_type, sizeof(pf->content_type), "Unknown");
}

#ifdef __SWITCH__
#include <switch.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "platform.h"
#include "util.h"
#include "model.h"
#include "convert.h"
#include "nsp.h"
#include "pkg.h"
#include "nup.h"
#include "nupkg.h"
#include "nup_home.h"
#include "nup_stream.h"
#include "ov_blacklist.h"
#include "home.h"
#include "home_prebuild.h"
#include "sigcmd.h"

extern void ov_ss_reset_cancel(void);

static bool g_ss_inited = false;
static OvNupProgressFn g_prog_cb = NULL;
static void *g_prog_ctx = NULL;
static float g_sub_from = 0.0f;
static float g_sub_to = 1.0f;

static bool ss_progress_bridge(float frac, const char *text) {
    if (g_prog_cb) return g_prog_cb(g_prog_ctx, frac, text ? text : "");
    return true;
}

static void set_sub_progress(float from, float to) {
    g_sub_from = from;
    g_sub_to = to;
}

static bool ss_sub_progress(float frac, const char *text) {
    if (!g_prog_cb) return true;
    float scaled = frac < 0.0f ? -1.0f : (g_sub_from + (g_sub_to - g_sub_from) * frac);
    return g_prog_cb(g_prog_ctx, scaled, text ? text : "");
}

static bool ss_dlc_progress(float frac, const char *text) {
    if (!g_prog_cb) return true;
    char stage[160];
    if (text && text[0]) snprintf(stage, sizeof(stage), "Installing DLC: %.140s", text);
    else snprintf(stage, sizeof(stage), "Installing DLC...");
    float scaled = frac < 0.0f ? -1.0f : (g_sub_from + (g_sub_to - g_sub_from) * frac);
    return g_prog_cb(g_prog_ctx, scaled, stage);
}

static int nup_vfs_read(void *user, uint64_t off, void *buf, size_t n) {
    VfsFile *f = (VfsFile *)user;
    size_t got = 0;
    if (vfs_read(f, (int64_t)off, buf, n, &got) != 0 || got != n) return -1;
    return 0;
}

static bool get_console_fw(uint32_t *maj, uint32_t *min, uint32_t *mic) {
    *maj = *min = *mic = 0;
    SetSysFirmwareVersion fw;
    memset(&fw, 0, sizeof(fw));
    if (R_SUCCEEDED(setsysInitialize())) {
        Result rc = setsysGetFirmwareVersion(&fw);
        setsysExit();
        if (R_SUCCEEDED(rc) && fw.major > 0) {
            *maj = fw.major;
            *min = fw.minor;
            *mic = fw.micro;
            return true;
        }
    }
    u32 hv = hosversionGet();
    if (hv > 0) {
        *maj = HOSVER_MAJOR(hv);
        *min = HOSVER_MINOR(hv);
        *mic = HOSVER_MICRO(hv);
        return true;
    }
    return false;
}

static bool fw_greater(uint32_t a1, uint32_t a2, uint32_t a3, uint32_t b1, uint32_t b2, uint32_t b3) {
    if (a1 != b1) return a1 > b1;
    if (a2 != b2) return a2 > b2;
    return a3 > b3;
}

static bool nup_base_is_empty(const Nup *nup, const NupTitle *base) {
    if (!nup || !base) return false;
    return base->romfs == NUP_NONE && (base->exefs == NUP_NONE || nup_exefs_span_count(nup, base) == 0);
}

bool ov_nup_is_nup_name(const char *name) {
    if (!name) return false;
    const char *dot = strrchr(name, '.');
    return dot && strcasecmp(dot, ".nup") == 0;
}

bool ov_nup_is_dump_name(const char *name) {
    if (!name) return false;
    return nsp_is_dump(name);
}

static void find_keys_path(char *out, size_t outn) {
    ov_keyscan_find(out, outn, SS_ROOT);
}

static void refresh_journal_state(OvNupState *st) {
    bool d = false;
    st->journal_pending = (vfs_stat(VFS_SD, JOURNAL_INI, &d, NULL) == 0 && !d);
    st->journal_summary[0] = 0;
    if (st->journal_pending) {
        char *jt = read_text(VFS_SD, JOURNAL_INI, 4096);
        char from_s[64] = "", to_s[64] = "";
        if (jt) {
            ini_get(jt, "from", from_s, sizeof(from_s));
            ini_get(jt, "to", to_s, sizeof(to_s));
            free(jt);
        }
        if (from_s[0] || to_s[0]) {
            snprintf(st->journal_summary, sizeof(st->journal_summary),
                     "Pending switch journal (from=%s -> to=%s)",
                     from_s[0] ? from_s : "none", to_s[0] ? to_s : "none");
        } else {
            snprintf(st->journal_summary, sizeof(st->journal_summary),
                     "Pending switch journal detected (%s)", JOURNAL_INI);
        }
    }
}

static void refresh_sig_and_home_ready(OvNupState *st) {
    SigSource src = plat_signature_source();
    bool plugin_on_sd = (vfs_stat(VFS_SD, SIGCMD_PLUGIN_FILE, NULL, NULL) == 0);
    switch (src) {
    case SIGSRC_HEN:
        st->sig_status = OV_SIG_READY;
        #ifdef OV_SWITCH1
        snprintf(st->sig_label, sizeof(st->sig_label), "Atmosphere (Switch 1): Ready");
#else
        snprintf(st->sig_label, sizeof(st->sig_label), "kaiHEN sigpatches: ACTIVE");
#endif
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

    find_keys_path(st->keys_path, sizeof(st->keys_path));
    st->keys_present = (st->keys_path[0] != 0);
    refresh_journal_state(st);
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
        app_log("OunceVault v2B installer bridge initialized (SeedSwap %s)", SEEDSWAP_VERSION);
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

static bool ov_vfs_validate_read(void *ctx, uint64_t off, void *dst, size_t len) {
    return nup_vfs_read(ctx, off, dst, len) == 0;
}

static bool ov_validate_vfs_dump(const char *path, const char *filename, uint64_t total_sz,
                                 char *err_out, size_t err_cap) {
    VfsFile *vf = vfs_open(VFS_SD, path, false);
    if (!vf) {
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Cannot open file (%s)", vfs_last_error());
        return false;
    }
    bool ok = ov_validate_dump_reader(filename, total_sz, ov_vfs_validate_read, vf, err_out, err_cap);
    vfs_close(vf);
    return ok;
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
    char val_err[200] = "";
    if (!ov_validate_dump_reader(it->filename, (uint64_t)total_sz, ov_vfs_validate_read, f, val_err, sizeof(val_err))) {
        vfs_close(f);
        it->valid = false;
        snprintf(it->note, sizeof(it->note), "%.120s", val_err[0] ? val_err : "Corrupted NUP file");
        return;
    }
    char err[160] = "";
    Nup *nup = nup_open(nup_vfs_read, f, (uint64_t)total_sz, err, sizeof(err));
    if (!nup) {
        vfs_close(f);
        it->valid = false;
        if (strstr(err, "empty base")) it->empty_base = true;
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
    it->addons = nup_addon_count(nup);
    if (base) {
        it->kind = OV_DUMP_KIND_BASE;
        it->title_id = nsp_base_id(base->title_id);
        it->empty_base = nup_base_is_empty(nup, base);
    } else if (newest && newest->update) {
        it->kind = OV_DUMP_KIND_UPDATE;
        it->title_id = nsp_base_id(newest->title_id);
    } else if (newest) {
        it->kind = OV_DUMP_KIND_BASE;
        it->title_id = nsp_base_id(newest->title_id);
    } else if (it->addons > 0) {
        it->kind = OV_DUMP_KIND_DLC;
    }

    if (newest) {
        uint64_t rsz = 0, csz = 0;
        if (nup_romfs_size(nup, newest, &rsz, err, sizeof(err)) &&
            nup_exefs_image_capacity(nup, newest, &csz, err, sizeof(err)) && rsz > 0) {
            it->est_nand_bytes = home_prebuild_need(rsz, home_prebuild_code_room(csz));
        }
    }
    if (it->addons > 0) {
        snprintf(it->note, sizeof(it->note), "Includes %d bundled DLC — installs after base game (extra time & space)", it->addons);
    } else if (it->empty_base) {
        snprintf(it->note, sizeof(it->note), "Empty base (game-key card) — content in update");
    }
    nup_close(nup);
    vfs_close(f);
}

static void probe_encrypted_item(OvNupItem *it, const Library *lib, const char *keys_path) {
    bool is_dir = false;
    int64_t total_sz = 0;
    if (vfs_stat(VFS_SD, it->path, &is_dir, &total_sz) != 0 || is_dir || total_sz <= 0) {
        it->valid = false;
        snprintf(it->note, sizeof(it->note), "Cannot read %s (%s)", it->fmt_label, vfs_last_error());
        return;
    }
    it->size = (uint64_t)total_sz;
    it->est_nand_bytes = it->size;

    {
        char val_err[200] = "";
        if (!ov_validate_vfs_dump(it->path, it->filename, (uint64_t)total_sz, val_err, sizeof(val_err))) {
            it->valid = false;
            snprintf(it->note, sizeof(it->note), "%.120s", val_err[0] ? val_err : "Corrupted container");
            return;
        }
    }

    NspInfo ni;
    memset(&ni, 0, sizeof(ni));
    snprintf(ni.path, sizeof(ni.path), "%.319s", it->path);
    snprintf(ni.file, sizeof(ni.file), "%.255s", it->filename);
    ni.size = total_sz;
    if (strlen(it->filename) >= 4) {
        snprintf(ni.container, sizeof(ni.container), "%.7s", it->filename + strlen(it->filename) - 4);
        for (char *c = ni.container; *c; c++) *c = (char)tolower((unsigned char)*c);
    }
    nsp_name_from_file(it->filename, ni.name, sizeof(ni.name));

    if (!nsp_inspect(&ni)) {
        it->valid = false;
        snprintf(it->note, sizeof(it->note), "%.120s", ni.err[0] ? ni.err : "Invalid container header");
        return;
    }

    if (ni.name[0]) snprintf(it->name, sizeof(it->name), "%.127s", ni.name);
    else snprintf(it->name, sizeof(it->name), "%.127s", it->filename);
    if (ni.version[0]) snprintf(it->version, sizeof(it->version), "%.31s", ni.version);
    if (ni.title_id) it->title_id = nsp_base_id(ni.title_id);

    if (ni.kind == NSP_DLC) {
        it->kind = OV_DUMP_KIND_DLC;
        it->valid = true;
        it->addons = 1;
        it->keys_missing = (!keys_path || !keys_path[0]);
        snprintf(it->note, sizeof(it->note), "%s",
                 it->keys_missing ? "Standalone DLC — requires prod.keys" : "Standalone DLC add-on");
        return;
    }
    if (ni.kind == NSP_UPDATE) {
        it->kind = OV_DUMP_KIND_UPDATE;
        it->valid = true;
        it->keys_missing = (!keys_path || !keys_path[0]);
        snprintf(it->note, sizeof(it->note), "%s",
                 it->keys_missing ? "Standalone Update — requires prod.keys" : "Standalone Update package");
        return;
    }
    it->kind = OV_DUMP_KIND_BASE;

    if (!keys_path || !keys_path[0]) {
        it->valid = true;
        it->keys_missing = true;
        snprintf(it->note, sizeof(it->note), "Requires %s", OV_DEFAULT_KEYS_DISPLAY);
        return;
    }

    ConvertPlan plan;
    memset(&plan, 0, sizeof(plan));
    char err[256] = "";
    if (!convert_plan(lib, it->path, NULL, keys_path, &plan, err, sizeof(err))) {
        it->valid = false;
        snprintf(it->note, sizeof(it->note), "%.120s", err[0] ? err : "Could not inspect container");
        return;
    }

    it->valid = true;
    it->keys_missing = false;
    it->addons = plan.addons;
    if (plan.display_version[0]) {
        snprintf(it->version, sizeof(it->version), "%.31s", plan.display_version);
    }
    if (plan.count > 0) {
        const ConvertProgram *c = &plan.programs[0];
        if (c->name[0]) snprintf(it->name, sizeof(it->name), "%.127s", c->name);
        if (c->publisher[0]) snprintf(it->publisher, sizeof(it->publisher), "%.95s", c->publisher);
        it->title_id = plan.app_id ? plan.app_id : (c->program_id & ~0xFFFull);
        if (c->romfs_size > 0) {
            uint64_t code_sz = c->code_image_size ? c->code_image_size : (32ULL << 20);
            it->est_nand_bytes = home_prebuild_need(c->romfs_size, home_prebuild_code_room(code_sz));
        }
    }
    if (it->addons > 0) {
        snprintf(it->note, sizeof(it->note), "Includes %d DLC add-on(s)", it->addons);
    }
}

static void probe_dump_item(OvNupItem *it, const Library *lib, const char *keys_path) {
    it->format = ov_nup_format_from_name(it->filename);
    snprintf(it->fmt_label, sizeof(it->fmt_label), "%s", ov_nup_format_label(it->format));
    it->needs_keys = (it->format != OV_DUMP_NUP);
    it->keys_missing = false;
    it->empty_base = false;

    if (it->format == OV_DUMP_NUP) {
        probe_nup_item(it);
    } else {
        probe_encrypted_item(it, lib, keys_path);
    }
}

static int cmp_nup(const void *a, const void *b) {
    const OvNupItem *x = (const OvNupItem *)a;
    const OvNupItem *y = (const OvNupItem *)b;
    return strcasecmp(x->name, y->name);
}

static void match_scanned_items(OvNupState *st) {
    for (int i = 0; i < st->count; i++) {
        OvNupItem *it = &st->items[i];
        for (int j = 0; j < st->home_count; j++) {
            if (it->title_id && it->title_id == st->home[j].app_id && st->home[j].complete) {
                it->matched_home_tid = st->home[j].app_id;
                snprintf(it->matched_home_name, sizeof(it->matched_home_name), "%.95s", st->home[j].name);
                if (it->kind == OV_DUMP_KIND_BASE) it->already_on_home = true;
                break;
            }
        }
        if (it->kind == OV_DUMP_KIND_DLC && !it->keys_missing) {
            if (it->matched_home_tid) {
                snprintf(it->note, sizeof(it->note), "Standalone DLC -> %.72s (HOME)", it->matched_home_name);
            } else {
                snprintf(it->note, sizeof(it->note), "Standalone DLC — install base %016llX first",
                         (unsigned long long)it->title_id);
            }
        } else if (it->kind == OV_DUMP_KIND_UPDATE && !it->keys_missing) {
            for (int k = 0; k < st->count; k++) {
                if (k != i && st->items[k].kind == OV_DUMP_KIND_BASE &&
                    st->items[k].format != OV_DUMP_NUP &&
                    st->items[k].title_id && st->items[k].title_id == it->title_id) {
                    snprintf(it->matched_base_path, sizeof(it->matched_base_path), "%.511s", st->items[k].path);
                    break;
                }
            }
            if (it->matched_home_tid) {
                snprintf(it->note, sizeof(it->note), "Update -> installed HOME title %.60s", it->matched_home_name);
            } else if (it->matched_base_path[0]) {
                snprintf(it->note, sizeof(it->note), "Update -> pairs with Base dump in project_spider/ or on SD");
            } else {
                snprintf(it->note, sizeof(it->note), "Standalone Update — base %016llX not found",
                         (unsigned long long)it->title_id);
            }
        }
    }
}

void ov_nup_scan(OvNupState *st, bool user_mounted) {
    st->count = 0;
    st->home_count = 0;
    st->incomplete_count = 0;
    st->scanned = true;
    if (!g_ss_inited) {
        if (!ov_nup_init(st)) return;
    }

    refresh_sig_and_home_ready(st);

    // 1. List HOME-installed titles (including incomplete/orphaned entries where complete == 0)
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
        ht->contents = hlist[i].contents;
        ht->on_nand = (hlist[i].where == HOME_NAND);
        ht->complete = hlist[i].complete;
        ht->dlc = hlist[i].dlc;
        if (!ht->complete) st->incomplete_count++;
    }
    free(hlist);

    if (st->incomplete_count > 0) {
        app_log("Scan: detected %d incomplete HOME install(s)", st->incomplete_count);
    }
    if (st->journal_pending) {
        app_log("Scan: %s", st->journal_summary);
    }

    // 2. Scan root USER NAND (user:/, recursively) AND the SD card (sdmc:/, recursively) for .nup/.nsp/.nsz/.xci/.xcz dumps.
    //    Discovery is done by the portable walker (ov_dumpscan.c); probing is unchanged.
    {
        OvDumpFound *found = (OvDumpFound *)calloc(OV_MAX_NUPS, sizeof(OvDumpFound));
        int nf = 0;
        if (found) {
            if (user_mounted) nf = ov_dumpscan_nand("user:/", found, OV_MAX_NUPS, nf); // whole root USER NAND, incl. project_spider
            nf = ov_dumpscan_sd("sdmc:/", found, OV_MAX_NUPS, nf);

            Library lib;
            memset(&lib, 0, sizeof(lib));
            lib_load(&lib);
            for (int i = 0; i < nf && st->count < OV_MAX_NUPS; i++) {
                char vpath[512];
                ov_nup_to_vfs_path(found[i].path, vpath, sizeof(vpath));
                if (has_path(st, vpath)) continue;
                OvNupItem *it = &st->items[st->count++];
                memset(it, 0, sizeof(*it));
                snprintf(it->path, sizeof(it->path), "%.511s", vpath);
                snprintf(it->rel_path, sizeof(it->rel_path), "%.255s", found[i].rel_path);
                snprintf(it->filename, sizeof(it->filename), "%.159s", found[i].filename);
                snprintf(it->name, sizeof(it->name), "%.127s", found[i].filename);
                it->is_split = found[i].is_split;
                it->on_sd = found[i].on_sd;
                probe_dump_item(it, &lib, st->keys_path);
            }
            lib_free(&lib);
            free(found);
        }

        if (st->count > 1) qsort(st->items, (size_t)st->count, sizeof(OvNupItem), cmp_nup);
        match_scanned_items(st);
    }
}

bool ov_nup_refresh_keys(OvNupState *st, bool force) {
    if (!st || !g_ss_inited) return false;
    char found[OV_KEYSCAN_PATH_MAX];
    find_keys_path(found, sizeof(found));
    bool present = found[0] != 0;
    if (!force && st->keys_present == present && strcmp(st->keys_path, found) == 0) return false;
    snprintf(st->keys_path, sizeof(st->keys_path), "%s", found);
    st->keys_present = present;
    if (st->count > 0) {
        Library lib;
        memset(&lib, 0, sizeof(lib));
        lib_load(&lib);
        for (int i = 0; i < st->count; i++) {
            OvNupItem *it = &st->items[i];
            if (it->format == OV_DUMP_NUP) continue;
            it->matched_home_tid = 0;
            it->matched_home_name[0] = 0;
            it->already_on_home = false;
            it->matched_base_path[0] = 0;
            it->title_id = 0;
            it->addons = 0;
            it->est_nand_bytes = 0;
            snprintf(it->name, sizeof(it->name), "%.127s", it->filename);
            probe_dump_item(it, &lib, st->keys_path);
        }
        lib_free(&lib);
        // Rebuild matching data for all entries to avoid stale associations.
        for (int i = 0; i < st->count; i++) {
            OvNupItem *it = &st->items[i];
            it->matched_home_tid = 0;
            it->matched_home_name[0] = 0;
            it->already_on_home = false;
            it->matched_base_path[0] = 0;
        }
        match_scanned_items(st);
    }
    app_log("Keys: %s%s", present ? "using " : "prod.keys not found", found);
    return true;
}

void ov_nup_preflight(const OvNupState *st, const char *dump_path, OvPreflight *out) {
    ov_nup_preflight_target(st, dump_path, false, out);
}

void ov_nup_preflight_target(const OvNupState *st, const char *dump_path_in, bool to_sd, OvPreflight *out) {
    memset(out, 0, sizeof(*out));
    bool direct_home_update = false;
    out->headroom_bytes = OV_SPACE_HEADROOM;
    char vfs_path_buf[512];
    ov_nup_to_vfs_path(dump_path_in, vfs_path_buf, sizeof(vfs_path_buf));
    const char *dump_path = vfs_path_buf;
    const HomeWhere pf_where = to_sd ? HOME_SD : HOME_NAND;
    const char *pf_label = to_sd ? "SD Card (HOME)" : "System Memory (NAND)";
    if (!dump_path || !dump_path[0]) {
        out->hard_blocked = true;
        snprintf(out->hard_reason, sizeof(out->hard_reason), "No file selected.");
        out->ready = true;
        return;
    }

    const char *fname = strrchr(dump_path, '/');
    fname = fname ? fname + 1 : dump_path;
    out->format = ov_nup_format_from_name(fname);
    out->needs_keys = (out->format != OV_DUMP_NUP);
    out->has_console_fw = get_console_fw(&out->console_fw_major, &out->console_fw_minor, &out->console_fw_micro);

    bool jdir = false;
    out->journal_pending = (vfs_stat(VFS_SD, JOURNAL_INI, &jdir, NULL) == 0 && !jdir);
    if (out->journal_pending) {
        out->hard_blocked = true;
        snprintf(out->hard_reason, sizeof(out->hard_reason),
                 "Unfinished switch journal detected. Open Incomplete Operations / Log tab to clean up first.");
    }

    bool is_dir = false;
    int64_t total_sz = 0;
    if (vfs_stat(VFS_SD, dump_path, &is_dir, &total_sz) != 0 || is_dir || total_sz <= 0) {
        out->hard_blocked = true;
        snprintf(out->hard_reason, sizeof(out->hard_reason), "Cannot read source file (%s).", vfs_last_error());
        pf_set_content_type(out);
        out->ready = true;
        return;
    }

    int64_t nand_free = -1;
    char space_err[160] = "";
    bool nand_ok = home_where_ready(pf_where, &nand_free, space_err, sizeof(space_err));
    out->free_bytes = (nand_ok && nand_free > 0) ? (uint64_t)nand_free : 0;
    snprintf(out->storage_label, sizeof(out->storage_label), "%s", pf_label);
    if (out->format == OV_DUMP_NUP) {
        out->keys_ok = true;
    } else {
        char kp[OV_KEYSCAN_PATH_MAX] = "";
        find_keys_path(kp, sizeof(kp));
        out->keys_ok = (kp[0] != 0);
    }

    {
        char val_err[200] = "";
        if (!ov_validate_vfs_dump(dump_path, fname, (uint64_t)total_sz, val_err, sizeof(val_err))) {
            out->hard_blocked = true;
            snprintf(out->hard_reason, sizeof(out->hard_reason), "%.190s",
                     val_err[0] ? val_err : "Corrupted or truncated game file.");
            pf_set_content_type(out);
            out->ready = true;
            return;
        }
    }

    if (out->format == OV_DUMP_NUP) {
        snprintf(out->storage_label, sizeof(out->storage_label), "%s", pf_label);
        out->keys_ok = true;
        out->required_bytes = (uint64_t)total_sz;

        VfsFile *f = vfs_open(VFS_SD, dump_path, false);
        if (!f) {
            out->hard_blocked = true;
            snprintf(out->hard_reason, sizeof(out->hard_reason), "Cannot open .nup (%s).", vfs_last_error());
        } else {
            char err[240] = "";
            Nup *nup = nup_open(nup_vfs_read, f, (uint64_t)total_sz, err, sizeof(err));
            if (!nup) {
                if (strstr(err, "empty base")) {
                    out->empty_base = true;
                    out->empty_base_has_update = false;
                }
                out->hard_blocked = true;
                snprintf(out->hard_reason, sizeof(out->hard_reason), "%.190s", err[0] ? err : "Invalid .nup container.");
            } else {
                const NupTitle *base = nup_base(nup);
                const NupTitle *newest = nup_newest(nup);
                out->has_base = (base != NULL);
                out->has_update = (newest != NULL && newest->update);
                out->dlc_count = nup_addon_count(nup);
                out->has_dlc = (out->dlc_count > 0);

                if (base && nup_base_is_empty(nup, base)) {
                    out->empty_base = true;
                    out->empty_base_has_update = out->has_update;
                    pf_add_warn(out, "Empty base (game-key card): game data lives in the update branch.");
                }

                uint64_t br = 0, bc = 0, ur = 0, uc = 0;
                char e2[160] = "";
                if (base && !out->empty_base) {
                    if (nup_romfs_size(nup, base, &br, e2, sizeof(e2))) out->base_bytes += br;
                    if (nup_exefs_image_capacity(nup, base, &bc, e2, sizeof(e2))) out->base_bytes += bc;
                }
                if (newest && newest->update) {
                    if (nup_romfs_size(nup, newest, &ur, e2, sizeof(e2))) out->update_bytes += ur;
                    if (nup_exefs_image_capacity(nup, newest, &uc, e2, sizeof(e2))) out->update_bytes += uc;
                }
                for (int i = 0; i < out->dlc_count; i++) {
                    uint64_t ar = 0;
                    if (nup_romfs_size(nup, nup_addon(nup, i), &ar, e2, sizeof(e2))) out->dlc_bytes += ar;
                }
                if (newest) {
                    uint64_t nr = 0, nc = 0;
                    if (nup_romfs_size(nup, newest, &nr, e2, sizeof(e2)) &&
                        nup_exefs_image_capacity(nup, newest, &nc, e2, sizeof(e2)) && nr > 0) {
                        out->required_bytes = home_prebuild_need(nr, home_prebuild_code_room(nc));
                    }
                }
                if (out->dlc_count > 0) {
                    out->required_bytes += out->dlc_bytes;
                    char dsz[32], wm[148];
                    fmt_bytes((int64_t)out->dlc_bytes, dsz, sizeof(dsz));
                    snprintf(wm, sizeof(wm),
                             "Bundled DLC (%d, ~%s): installs after base game and adds extra time & space.",
                             out->dlc_count, dsz);
                    pf_add_warn(out, wm);
                    char dlc_keys[OV_KEYSCAN_PATH_MAX] = "";
                    if (st && !st->keys_present) find_keys_path(dlc_keys, sizeof(dlc_keys));
                    if (st && !st->keys_present && !dlc_keys[0]) {
                        pf_add_warn(out, "Note: HOME DLC installation requires prod.keys (base .nup installs without keys).");
                    }
                }
                nup_close(nup);
            }
            vfs_close(f);
        }

        if (!nand_ok) {
            out->space_ok = false;
            if (!out->hard_blocked) {
                out->hard_blocked = true;
                if (space_err[0]) snprintf(out->hard_reason, sizeof(out->hard_reason), "%.190s", space_err);
                else snprintf(out->hard_reason, sizeof(out->hard_reason), "%s storage is not ready.", pf_label);
            }
        } else {
            out->space_ok = ((uint64_t)nand_free >= out->required_bytes + out->headroom_bytes);
            if (!out->space_ok && !out->hard_blocked) {
                char need_s[32], free_s[32];
                fmt_bytes((int64_t)(out->required_bytes + out->headroom_bytes), need_s, sizeof(need_s));
                fmt_bytes(nand_free, free_s, sizeof(free_s));
                out->hard_blocked = true;
                snprintf(out->hard_reason, sizeof(out->hard_reason),
                         "Not enough %s space: need %s (incl. 128 MB headroom), have %s free.",
                         to_sd ? "SD Card" : "NAND", need_s, free_s);
            }
        }
    } else {
        // Encrypted container: NSP / NSZ / XCI / XCZ
        snprintf(out->storage_label, sizeof(out->storage_label), "%s", pf_label);
        out->required_bytes = (uint64_t)total_sz;

        char keys_path[OV_KEYSCAN_PATH_MAX] = "";
        find_keys_path(keys_path, sizeof(keys_path));

        char *keys = keys_path[0] ? keys_read(keys_path) : NULL;
        out->keys_ok = (keys != NULL);

        if (!keys) {
            // Still inspect unencrypted PFS0/XCI header for content type
            NspInfo ni;
            memset(&ni, 0, sizeof(ni));
            snprintf(ni.path, sizeof(ni.path), "%.319s", dump_path);
            snprintf(ni.file, sizeof(ni.file), "%.255s", fname);
            ni.size = total_sz;
            if (nsp_inspect(&ni)) {
                out->has_base = (ni.kind == NSP_BASE);
                out->has_update = (ni.kind == NSP_UPDATE || ni.with_update);
                out->has_dlc = (ni.kind == NSP_DLC);
                if (ni.kind == NSP_UPDATE) out->patch_without_base = true;
            }
            out->hard_blocked = true;
            snprintf(out->hard_reason, sizeof(out->hard_reason),
                     "prod.keys missing or unreadable. Place console keys at %s.", OV_DEFAULT_KEYS_DISPLAY);
        } else {
            VfsFile *f = vfs_open(VFS_SD, dump_path, false);
            if (!f) {
                out->hard_blocked = true;
                snprintf(out->hard_reason, sizeof(out->hard_reason), "Cannot open container (%s).", vfs_last_error());
            } else {
                char err[240] = "";
                Pkg *pkg = pkg_open(nup_vfs_read, f, (uint64_t)total_sz, keys, err, sizeof(err));
                if (!pkg) {
                    out->hard_blocked = true;
                    snprintf(out->hard_reason, sizeof(out->hard_reason), "%.190s", err[0] ? err : "Failed to parse container.");
                } else {
                    uint32_t max_req = 0;
                    for (int k = 0;; k++) {
                        const PkgMeta *m = pkg_meta(pkg, META_APPLICATION, k);
                        if (!m) break;
                        out->has_base = true;
                        if (m->required > max_req) max_req = m->required;
                        for (int c = 0; c < m->count; c++) out->base_bytes += m->contents[c].size;
                    }
                    for (int k = 0;; k++) {
                        const PkgMeta *m = pkg_meta(pkg, META_PATCH, k);
                        if (!m) break;
                        out->has_update = true;
                        if (m->required > max_req) max_req = m->required;
                        for (int c = 0; c < m->count; c++) out->update_bytes += m->contents[c].size;
                    }
                    for (int k = 0;; k++) {
                        const PkgMeta *m = pkg_meta(pkg, META_AOC, k);
                        if (!m) break;
                        out->has_dlc = true;
                        out->dlc_count++;
                        for (int c = 0; c < m->count; c++) out->dlc_bytes += m->contents[c].size;
                    }

                    if (max_req > 0) {
                        out->has_req_fw = true;
                        out->req_fw_major = (max_req >> 26) & 0x3Fu;
                        out->req_fw_minor = (max_req >> 20) & 0x3Fu;
                        out->req_fw_micro = (max_req >> 16) & 0x0Fu;
                        if (out->has_console_fw &&
                            fw_greater(out->req_fw_major, out->req_fw_minor, out->req_fw_micro,
                                       out->console_fw_major, out->console_fw_minor, out->console_fw_micro)) {
                            out->fw_too_high = true;
                            char wm[148];
                            snprintf(wm, sizeof(wm), "Requires FW %u.%u.%u, console has %u.%u.%u.",
                                     out->req_fw_major, out->req_fw_minor, out->req_fw_micro,
                                     out->console_fw_major, out->console_fw_minor, out->console_fw_micro);
                            pf_add_warn(out, wm);
                        }
                    }

                    uint64_t pkg_base_tid = 0;
                    const PkgMeta *m_app = pkg_meta(pkg, META_APPLICATION, 0);
                    const PkgMeta *m_pat = pkg_meta(pkg, META_PATCH, 0);
                    const PkgMeta *m_aoc = pkg_meta(pkg, META_AOC, 0);
                    if (m_app) pkg_base_tid = nsp_base_id(m_app->title_id);
                    else if (m_pat) pkg_base_tid = nsp_base_id(m_pat->other_id ? m_pat->other_id : m_pat->title_id);
                    else if (m_aoc) pkg_base_tid = nsp_base_id(m_aoc->other_id ? m_aoc->other_id : m_aoc->title_id);
                    out->target_base_tid = pkg_base_tid;

                    const OvHomeTitle *matched_home = NULL;
                    if (st && pkg_base_tid) {
                        for (int h = 0; h < st->home_count; h++) {
                            if (st->home[h].app_id == pkg_base_tid && st->home[h].complete) {
                                matched_home = &st->home[h];
                                snprintf(out->target_home_name, sizeof(out->target_home_name), "%.95s", st->home[h].name);
                                break;
                            }
                        }
                    }

                    if (!out->has_base && out->has_dlc && !out->has_update) {
                        out->kind = OV_DUMP_KIND_DLC;
                        if (!matched_home && !out->hard_blocked) {
                            out->hard_blocked = true;
                            snprintf(out->hard_reason, sizeof(out->hard_reason),
                                     "Base game %016llX is not installed on HOME. Install the base game first.",
                                     (unsigned long long)pkg_base_tid);
                        }
                    } else if (!out->has_base && out->has_update) {
                        out->kind = OV_DUMP_KIND_UPDATE;
                        // Look for matching Base dump in project_spider/ to pair with this update
                        if (st && pkg_base_tid) {
                            for (int k = 0; k < st->count; k++) {
                                if (st->items[k].kind == OV_DUMP_KIND_BASE &&
                                    st->items[k].format != OV_DUMP_NUP &&
                                    st->items[k].title_id == pkg_base_tid) {
                                    snprintf(out->paired_base_path, sizeof(out->paired_base_path), "%.511s", st->items[k].path);
                                    out->required_bytes = st->items[k].size + (uint64_t)total_sz;
                                    break;
                                }
                            }
                        }
                        bool on_home = false, files_sd = false;
                        if (pkg_base_tid) {
                            on_home = matched_home != NULL;
                            if (!on_home) on_home = home_title_on_home(pkg_base_tid, &files_sd);
                            else {
                                bool sd = false;
                                home_title_on_home(pkg_base_tid, &sd);
                                files_sd = sd;
                            }
                        }
                        if (on_home && !files_sd) {
                            // Base already on HOME: install the update straight onto it.
                            out->patch_without_base = false;
                            direct_home_update = true;
                            out->required_bytes = (uint64_t)total_sz;
                            pf_add_warn(out, "Will update installed HOME title directly (no base dump needed).");
                        } else if (!out->paired_base_path[0]) {
                            out->patch_without_base = true;
                            if (!out->hard_blocked) {
                                out->hard_blocked = true;
                                if (on_home && files_sd)
                                    snprintf(out->hard_reason, sizeof(out->hard_reason),
                                             "Base game %016llX on HOME runs from its SD library copy; update needs its Base NSP/NSZ/XCI in user:/project_spider/.",
                                             (unsigned long long)pkg_base_tid);
                                else
                                    snprintf(out->hard_reason, sizeof(out->hard_reason),
                                             "Base game %016llX is neither installed on HOME nor in user:/project_spider/.",
                                             (unsigned long long)pkg_base_tid);
                            }
                        } else {
                            pf_add_warn(out, "Will merge with matching Base dump in project_spider/.");
                        }
                    } else {
                        out->kind = OV_DUMP_KIND_BASE;
                    }

                    uint64_t sum = out->base_bytes + out->update_bytes + out->dlc_bytes;
                    if (sum > 0) out->required_bytes = sum;
                    if (direct_home_update) out->required_bytes = (uint64_t)total_sz;
                    pkg_close(pkg);
                }
                vfs_close(f);
            }
            memset(keys, 0, strlen(keys));
            free(keys);
        }

        int64_t sd_free = vfs_free_space(VFS_SD);
        bool nand_fits = nand_ok && nand_free >= 0 && ((uint64_t)nand_free >= out->required_bytes + out->headroom_bytes);
        // SD target: the installed contents land on the SD card itself, so the SD Card HOME free
        // space (nand_free above, queried for pf_where) already covers it; no separate staging check.
        bool sd_fits = to_sd || direct_home_update || (sd_free < 0) || ((uint64_t)sd_free >= out->required_bytes + out->headroom_bytes);
        out->space_ok = nand_fits && sd_fits;
        if (!nand_ok && !out->hard_blocked) {
            out->space_ok = false;
            out->hard_blocked = true;
            if (space_err[0]) snprintf(out->hard_reason, sizeof(out->hard_reason), "%.190s", space_err);
            else snprintf(out->hard_reason, sizeof(out->hard_reason), "%s storage is not ready.", pf_label);
        }
        if (!out->space_ok && !out->hard_blocked) {
            char need_s[32], free_s[32];
            fmt_bytes((int64_t)(out->required_bytes + out->headroom_bytes), need_s, sizeof(need_s));
            if (!nand_fits) {
                fmt_bytes(nand_free > 0 ? nand_free : 0, free_s, sizeof(free_s));
                out->hard_blocked = true;
                snprintf(out->hard_reason, sizeof(out->hard_reason),
                         "Not enough %s space: need %s (incl. 128 MB headroom), have %s free.",
                         to_sd ? "SD Card" : "NAND", need_s, free_s);
            } else {
                fmt_bytes(sd_free, free_s, sizeof(free_s));
                out->hard_blocked = true;
                snprintf(out->hard_reason, sizeof(out->hard_reason),
                         "Not enough SD staging space: need %s (incl. 128 MB headroom), have %s free.", need_s, free_s);
            }
        }
    }

    pf_set_content_type(out);
    out->ready = true;
    app_log("Preflight %s: type=%s reqFW=%u.%u.%u consoleFW=%u.%u.%u dlc=%d emptyBase=%d blocked=%d",
            fname, out->content_type,
            out->req_fw_major, out->req_fw_minor, out->req_fw_micro,
            out->console_fw_major, out->console_fw_minor, out->console_fw_micro,
            out->dlc_count, out->empty_base ? 1 : 0, out->hard_blocked ? 1 : 0);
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
        app_log("Plugin deploy failed: %s", msg);
        return false;
    }
    if (r == 0) {
        snprintf(msg, msgn, "seedswap-sig v1.13.0 is already up to date on SD:%s.", SIGCMD_PLUGIN_FILE);
    } else {
        snprintf(msg, msgn, "Deployed seedswap-sig v1.13.0 to SD:%s. Reboot / relaunch kaiHEN once!", SIGCMD_PLUGIN_FILE);
    }
    app_log("Plugin deploy: %s", msg);
    return true;
}

static bool install_encrypted_to_home(Library *lib, const char *dump_path, const char *update_path,
                                      const char *keys_path, bool to_sd, char *out_msg, size_t msgn) {
    char *keys = (keys_path && keys_path[0]) ? keys_read(keys_path) : NULL;
    if (!keys) {
        snprintf(out_msg, msgn,
                 "prod.keys not found or unreadable. Place your console keys at %s and try again.",
                 OV_DEFAULT_KEYS_DISPLAY);
        app_log("Install blocked: %s", out_msg);
        return false;
    }
    memset(keys, 0, strlen(keys));
    free(keys);

    if (lib && lib->journal_pending) {
        snprintf(out_msg, msgn,
                 "An unfinished switch journal needs attention first. Open Incomplete Operations or the Log tab to clean it up.");
        app_log("Install blocked by journal_pending");
        return false;
    }

    const char *upd = (update_path && update_path[0] && strcmp(update_path, dump_path) != 0) ? update_path : NULL;
    int addons = 0;

    if (!ss_progress_bridge(0.01f, upd ? "Planning Base + Update HOME install..." : "Planning HOME install...")) {
        snprintf(out_msg, msgn, "Install cancelled.");
        return false;
    }

    // Check if the base container also bundles DLC add-ons (non-fatal if convert_plan declines)
    if (lib) {
        ConvertPlan plan;
        memset(&plan, 0, sizeof(plan));
        char perr[200] = "";
        if (convert_plan(lib, dump_path, upd, keys_path, &plan, perr, sizeof(perr))) {
            addons = plan.addons;
        }
    }

    // Install original NCAs (Base + optional BKTR Update) directly to NAND HOME via HOME_FILES_DUMP.
    // This avoids SD staging and avoids program_rebuild()/code_pfs() which rejects BKTR patch NCAs.
    HomeTarget target;
    memset(&target, 0, sizeof(target));
    target.where = to_sd ? HOME_SD : HOME_NAND;
    target.files = HOME_FILES_DUMP;
    target.stub_package = false;

    HomeInstall hres;
    memset(&hres, 0, sizeof(hres));
    char err[400] = "";

    plat_keep_awake(true);
    set_sub_progress(0.02f, addons > 0 ? 0.90f : 1.00f);
    bool ok = home_install(dump_path, upd, keys_path, &target, NULL, 0, ss_sub_progress, &hres, err, sizeof(err));

    int dlc_added = 0;
    char dlc_note[160] = "";
    if (ok && addons > 0) {
        const char *one = dump_path;
        HomeDlcInfo dinfo;
        memset(&dinfo, 0, sizeof(dinfo));
        char derr[240] = "";
        set_sub_progress(0.90f, 1.00f);
        int dr = home_dlc_add(hres.app_id, &one, 1, keys_path, false, ss_sub_progress, &dinfo, derr, sizeof(derr));
        if (dr > 0) {
            dlc_added = dr;
            snprintf(dlc_note, sizeof(dlc_note), " (+%d DLC)", dlc_added);
        } else if (dr < 0 && derr[0]) {
            snprintf(dlc_note, sizeof(dlc_note), " (DLC skipped: %.110s)", derr);
            app_log("home_dlc_add skipped for %016llx: %s", (unsigned long long)hres.app_id, derr);
        }
    }
    plat_keep_awake(false);

    if (!ok) {
        snprintf(out_msg, msgn, "%.390s", err[0] ? err : "HOME install failed.");
        app_log("home_install failed (%s%s%s): %s", dump_path, upd ? " + " : "", upd ? upd : "", out_msg);
        return false;
    }

    char bl_note[96] = "";
    int bl_res = ov_blacklist_auto_clear_on_install(bl_note, sizeof(bl_note));
    char sz[32];
    fmt_bytes(hres.bytes, sz, sizeof(sz));
    snprintf(out_msg, msgn, "Installed '%s' (%016llX %s, %s%s) directly to HOME%s!%s%s",
             hres.name[0] ? hres.name : "Game",
             (unsigned long long)hres.app_id,
             hres.display_version[0] ? hres.display_version : "v0",
             sz, dlc_note,
             to_sd ? " on SD Card" : "",
             (bl_res == 1 && bl_note[0]) ? " " : "",
             (bl_res == 1 && bl_note[0]) ? bl_note : "");
    app_log("HOME direct install OK: %s", out_msg);
    return true;
}

bool ov_nup_install_path_to_home(OvNupState *st, const char *nup_path,
                                 OvNupProgressFn cb, void *ctx,
                                 bool *out_need_restart,
                                 char *out_msg, size_t msgn) {
    return ov_nup_install_path_to_home_target(st, nup_path, false, cb, ctx, out_need_restart, out_msg, msgn);
}

bool ov_nup_install_path_to_home_target(OvNupState *st, const char *nup_path_in, bool to_sd,
                                       OvNupProgressFn cb, void *ctx,
                                       bool *out_need_restart,
                                       char *out_msg, size_t msgn) {
    if (out_need_restart) *out_need_restart = false;
    char vfs_path_buf[512];
    ov_nup_to_vfs_path(nup_path_in, vfs_path_buf, sizeof(vfs_path_buf));
    const char *nup_path = vfs_path_buf;
    const HomeWhere inst_where = to_sd ? HOME_SD : HOME_NAND;
    const char *inst_label = to_sd ? "SD Card (HOME)" : "System Memory (NAND)";
    if (!g_ss_inited || !nup_path || !nup_path[0]) {
        snprintf(out_msg, msgn, "Installer engine not ready or empty dump path.");
        return false;
    }
#ifdef OV_SWITCH1
    if (ov_nup_format_from_name(nup_path_in) == OV_DUMP_NUP) {
        snprintf(out_msg, msgn, "Switch 2 .nup format is not supported on Switch 1. Use .nsp, .nsz, .xci, or .xcz.");
        return false;
    }
#endif

    ov_ss_reset_cancel();
    g_prog_cb = cb;
    g_prog_ctx = ctx;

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

    char keys_path[OV_KEYSCAN_PATH_MAX];
    find_keys_path(keys_path, sizeof(keys_path));

    bool ok = false;

    if (lib.journal_pending) {
        snprintf(out_msg, msgn,
                 "An unfinished switch journal needs attention first. Open Incomplete Operations or the Log tab to clean it up.");
        app_log("Install blocked by pending journal");
        goto done;
    }

    if (!nup_is_name(nup_path)) {
        // Determine dump kind & base Title ID from already-probed OvNupState (which used prod.keys),
        // falling back to nsp_inspect() if not in st->items[].
        OvDumpKind dkind = OV_DUMP_KIND_BASE;
        uint64_t dbase_tid = 0;
        const char *st_paired_base = NULL;
        bool matched_in_st = false;
        if (st) {
            for (int k = 0; k < st->count; k++) {
                if (strcmp(st->items[k].path, nup_path) == 0) {
                    dkind = st->items[k].kind;
                    dbase_tid = st->items[k].title_id;
                    if (st->items[k].matched_base_path[0]) st_paired_base = st->items[k].matched_base_path;
                    matched_in_st = true;
                    break;
                }
            }
        }
        if (!matched_in_st) {
            NspInfo ni;
            memset(&ni, 0, sizeof(ni));
            snprintf(ni.path, sizeof(ni.path), "%.319s", nup_path);
            const char *fn = strrchr(nup_path, '/');
            snprintf(ni.file, sizeof(ni.file), "%.255s", fn ? fn + 1 : nup_path);
            int64_t fsz = 0;
            vfs_stat(VFS_SD, nup_path, NULL, &fsz);
            ni.size = fsz;
            if (nsp_inspect(&ni)) {
                if (ni.kind == NSP_DLC) dkind = OV_DUMP_KIND_DLC;
                else if (ni.kind == NSP_UPDATE) dkind = OV_DUMP_KIND_UPDATE;
                dbase_tid = nsp_base_id(ni.title_id);
            }
        }

        if (dkind == OV_DUMP_KIND_DLC) {
            uint64_t base_tid = dbase_tid;
            if (!base_tid || !home_is_ours(base_tid)) {
                snprintf(out_msg, msgn, "Base game %016llX is not installed on HOME. Install the base game first.",
                         (unsigned long long)base_tid);
                goto done;
            }
            const char *one = nup_path;
            HomeDlcInfo dinfo;
            memset(&dinfo, 0, sizeof(dinfo));
            char derr[280] = "";
            plat_keep_awake(true);
            int dr = home_dlc_add(base_tid, &one, 1, keys_path, false, ss_progress_bridge, &dinfo, derr, sizeof(derr));
            plat_keep_awake(false);
            if (dr < 0) {
                snprintf(out_msg, msgn, "DLC install failed: %.260s", derr[0] ? derr : "unknown error");
                app_log("Standalone DLC install failed (%016llx): %s", (unsigned long long)base_tid, out_msg);
                goto done;
            }
            char sz[32];
            fmt_bytes(dinfo.bytes, sz, sizeof(sz));
            snprintf(out_msg, msgn, "Installed %d standalone DLC add-on(s) (%s) onto %016llX!",
                     dr, sz, (unsigned long long)base_tid);
            app_log("%s", out_msg);
            ok = true;
            goto done;
        }
        if (dkind == OV_DUMP_KIND_UPDATE) {
            uint64_t base_tid = dbase_tid;
            const char *base_path = st_paired_base;
            if (!base_path && st && base_tid) {
                for (int k = 0; k < st->count; k++) {
                    if (st->items[k].kind == OV_DUMP_KIND_BASE &&
                        st->items[k].format != OV_DUMP_NUP &&
                        st->items[k].title_id == base_tid) {
                        base_path = st->items[k].path;
                        break;
                    }
                }
            }
            bool files_sd = false;
            bool on_home = base_tid && home_title_on_home(base_tid, &files_sd);
            char uerr[400] = "";
            if (on_home && !files_sd) {
                HomeInstall ures;
                memset(&ures, 0, sizeof(ures));
                plat_keep_awake(true);
                ok = home_update_add(base_tid, nup_path, keys_path, ss_progress_bridge, &ures, uerr, sizeof(uerr));
                plat_keep_awake(false);
                if (ok) {
                    char dnote[120] = "";
                    const char *one = nup_path;
                    HomeDlcInfo dinfo;
                    memset(&dinfo, 0, sizeof(dinfo));
                    char derr[200] = "";
                    int dr = home_is_ours(base_tid) ? home_dlc_add(base_tid, &one, 1, keys_path, true, NULL, &dinfo, derr, sizeof(derr)) : 0;
                    if (dr > 0) snprintf(dnote, sizeof(dnote), " The update also holds %d DLC; install the DLC separately.", dr);
                    snprintf(out_msg, msgn, "Updated %s (%016llX) on HOME to v%u!%s",
                             ures.name[0] ? ures.name : "the game", (unsigned long long)base_tid, ures.version, dnote);
                    app_log("Standalone update installed onto HOME: %s", out_msg);
                    goto done;
                }
                app_log("Standalone update onto HOME %016llx failed: %s", (unsigned long long)base_tid,
                        uerr[0] ? uerr : "(no reason reported)");
                if (!base_path) {
                    snprintf(out_msg, msgn, "Update failed: %.380s", uerr[0] ? uerr : "unknown error");
                    goto done;
                }
            }
            if (!base_path) {
                snprintf(out_msg, msgn,
                         "Base game %016llX is neither installed on HOME nor in user:/project_spider/.",
                         (unsigned long long)base_tid);
                goto done;
            }
            ok = install_encrypted_to_home(&lib, base_path, nup_path, keys_path, to_sd, out_msg, msgn);
            goto done;
        }
        ok = install_encrypted_to_home(&lib, nup_path, NULL, keys_path, to_sd, out_msg, msgn);
        goto done;
    }

    // Existing .nup direct zero-SD HOME streaming path (unchanged)
    ConvertPlan plan;
    memset(&plan, 0, sizeof(plan));
    char err[400] = "";

    if (!convert_plan(&lib, nup_path, NULL, keys_path, &plan, err, sizeof(err))) {
        snprintf(out_msg, msgn, "%.390s", err[0] ? err : "Failed to plan .nup install.");
        app_log(".nup convert_plan failed: %s", out_msg);
        goto done;
    }

    if (plan.count == 1 && plan.programs[0].library < 0) {
        char wdir[SS_PATH_MAX + 32];
        snprintf(wdir, sizeof(wdir), "%s/%016llx", GAMES_DIR, (unsigned long long)plan.programs[0].program_id);
        if (vfs_stat(VFS_SD, wdir, NULL, NULL) == 0) {
            vfs_rmtree(VFS_SD, wdir);
        }
    }

    if (!nup_home_can(&plan)) {
        if (plan.count != 1) {
            snprintf(out_msg, msgn, "This .nup has %d programs; direct HOME streaming supports single-program .nup files.", plan.count);
        } else {
            snprintf(out_msg, msgn, "Cannot direct-stream this .nup to HOME (already in SeedSwap library or missing RomFS/ExeFS).");
        }
        app_log(".nup nup_home_can false: %s", out_msg);
        goto done;
    }

    int64_t free_b = -1;
    if (!home_where_ready(inst_where, &free_b, err, sizeof(err))) {
        snprintf(out_msg, msgn, "%.390s", err);
        goto done;
    }
    uint64_t need = nup_home_bytes(&plan);
    if (free_b >= 0 && (uint64_t)free_b < need + OV_SPACE_HEADROOM) {
        char need_s[32], free_s[32];
        fmt_bytes((int64_t)(need + OV_SPACE_HEADROOM), need_s, sizeof(need_s));
        fmt_bytes(free_b, free_s, sizeof(free_s));
        snprintf(out_msg, msgn, "Not enough %s: need %s (incl. 128 MB headroom), have %s free.", inst_label, need_s, free_s);
        goto done;
    }

    NupHomeStyle style;
    memset(&style, 0, sizeof(style));
    HomeInstall res;
    memset(&res, 0, sizeof(res));

    plat_keep_awake(true);
    if (plan.addons > 0) {
        set_sub_progress(0.00f, 0.85f);
        ok = nup_home_install(&lib, &plan, inst_where, keys_path, &style, ss_sub_progress, &res, err, sizeof(err));
    } else {
        ok = nup_home_install(&lib, &plan, inst_where, keys_path, &style, ss_progress_bridge, &res, err, sizeof(err));
    }


    if (!ok) {
        plat_keep_awake(false);
        snprintf(out_msg, msgn, "%.390s", err[0] ? err : "HOME installation failed.");
        app_log(".nup nup_home_install failed: %s", out_msg);
    } else if (plan.addons > 0) {
        // Base game succeeded — install bundled .nup DLC in a separate progress phase.
        // Never roll back the base game if DLC installation fails.
        ss_progress_bridge(0.85f, "Installing DLC...");
        set_sub_progress(0.85f, 1.00f);
        const char *dlc_paths[1] = { nup_path };
        HomeDlcInfo dinfo;
        memset(&dinfo, 0, sizeof(dinfo));
        char derr[320] = "";
        int dr = home_dlc_add(res.app_id, dlc_paths, 1, keys_path, false,
                              ss_dlc_progress, &dinfo, derr, sizeof(derr));
        plat_keep_awake(false);

        if (dr < 0) {
            snprintf(out_msg, msgn, "Game installed, DLC failed: %.300s",
                     derr[0] ? derr : "unknown error");
            app_log("Game %s (%016llx) installed, DLC failed: %s",
                    res.name, (unsigned long long)res.app_id, derr[0] ? derr : "unknown error");
        } else {
            char sz[32];
            fmt_bytes(res.bytes + dinfo.bytes, sz, sizeof(sz));
            if (dr > 0) {
                snprintf(out_msg, msgn, "Installed %s (%016llX, %s) + %d DLC to HOME in %s!",
                         res.name, (unsigned long long)res.app_id, sz, dr, inst_label);
                app_log("Installed .nup with %d DLC: %s", dr, out_msg);
            } else {
                snprintf(out_msg, msgn, "Installed %s (%016llX, %s) to HOME in %s!",
                         res.name, (unsigned long long)res.app_id, sz, inst_label);
                app_log("Installed .nup (0 new DLC added): %s", out_msg);
            }
        }
    } else {
        plat_keep_awake(false);
        char sz[32];
        fmt_bytes(res.bytes, sz, sizeof(sz));
        snprintf(out_msg, msgn, "Installed %s (%016llX, %s) to HOME in %s!",
                 res.name, (unsigned long long)res.app_id, sz, inst_label);
        app_log("Installed .nup: %s", out_msg);
    }

done:
    lib_free(&lib);
    g_prog_cb = NULL;
    g_prog_ctx = NULL;
    refresh_sig_and_home_ready(st);
    if (st) {
        HomeInstall *hlist = NULL;
        int hcap = 0;
        int hn = home_list(&hlist, &hcap);
        st->home_count = 0;
        st->incomplete_count = 0;
        for (int i = 0; i < hn && st->home_count < OV_MAX_HOME; i++) {
            OvHomeTitle *ht = &st->home[st->home_count++];
            memset(ht, 0, sizeof(*ht));
            ht->app_id = hlist[i].app_id;
            ht->version = hlist[i].version;
            snprintf(ht->name, sizeof(ht->name), "%.127s", hlist[i].name[0] ? hlist[i].name : "Unknown Title");
            snprintf(ht->display_version, sizeof(ht->display_version), "%.31s", hlist[i].display_version);
            ht->bytes = hlist[i].bytes > 0 ? (uint64_t)hlist[i].bytes : 0;
            ht->contents = hlist[i].contents;
            ht->on_nand = (hlist[i].where == HOME_NAND);
            ht->complete = hlist[i].complete;
            ht->dlc = hlist[i].dlc;
            if (!ht->complete) st->incomplete_count++;
        }
        free(hlist);
    }
    return ok;
}

bool ov_nup_install_to_home(OvNupState *st, int item_idx,
                            OvNupProgressFn cb, void *ctx,
                            bool *out_need_restart,
                            char *out_msg, size_t msgn) {
    if (!st || item_idx < 0 || item_idx >= st->count) {
        snprintf(out_msg, msgn, "No game dump selected.");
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
    bool was_incomplete = !st->home[home_idx].complete;
    if (!home_remove(app, err, sizeof(err))) {
        snprintf(msg, msgn, "%.310s", err[0] ? err : "Failed to remove title from HOME.");
        app_log("home_remove %016llx failed: %s", (unsigned long long)app, msg);
        return false;
    }
    snprintf(msg, msgn, "%s %s (%016llX) and freed storage space.",
             was_incomplete ? "Cleaned up incomplete install" : "Removed",
             name, (unsigned long long)app);
    app_log("%s", msg);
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
        app_log("home_repair_record %016llx failed: %s", (unsigned long long)app, msg);
        return false;
    }
    snprintf(msg, msgn, "Repaired HOME record for %s (%016llX).", name, (unsigned long long)app);
    app_log("%s", msg);
    return true;
}

bool ov_nup_clear_journal(OvNupState *st, char *msg, size_t msgn) {
    if (!g_ss_inited) {
        snprintf(msg, msgn, "Installer engine is not initialized.");
        return false;
    }
    if (vfs_stat(VFS_SD, JOURNAL_INI, NULL, NULL) != 0) {
        refresh_journal_state(st);
        snprintf(msg, msgn, "No pending journal file found.");
        return true;
    }
    if (vfs_delete(VFS_SD, JOURNAL_INI) != 0) {
        snprintf(msg, msgn, "Could not delete %s (%s).", JOURNAL_INI, vfs_last_error());
        app_log("clear_journal failed: %s", msg);
        return false;
    }
    refresh_journal_state(st);
    snprintf(msg, msgn, "Cleared pending switch journal (%s).", JOURNAL_INI);
    app_log("%s", msg);
    return true;
}

const char *ov_nup_get_log(void) {
    const char *t = app_log_tail();
    return (t && t[0]) ? t : "[No log entries yet]";
}

bool ov_nup_save_log(char *out_path, size_t pathn, char *out_msg, size_t msgn) {
    if (!g_ss_inited) {
        snprintf(out_msg, msgn, "Installer engine is not initialized.");
        return false;
    }
    if (!mkdirs(VFS_SD, OV_LOGS_SD_DIR)) {
        snprintf(out_msg, msgn, "Could not create %s (%s).", OV_LOGS_DISPLAY_DIR, vfs_last_error());
        app_log("save_log mkdirs failed: %s", out_msg);
        return false;
    }

    time_t now = time(NULL);
    struct tm tm_buf;
    struct tm *tm = localtime_r(&now, &tm_buf);
    char fname[64];
    if (tm) {
        snprintf(fname, sizeof(fname), "ouncevault_%04d%02d%02d_%02d%02d%02d.log",
                 tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
                 tm->tm_hour, tm->tm_min, tm->tm_sec);
    } else {
        snprintf(fname, sizeof(fname), "ouncevault_%llu.log", (unsigned long long)now);
    }

    char sd_path[192];
    snprintf(sd_path, sizeof(sd_path), "%s/%s", OV_LOGS_SD_DIR, fname);
    if (out_path && pathn) {
        snprintf(out_path, pathn, "%s/%s", OV_LOGS_DISPLAY_DIR, fname);
    }

    // Prefer full SD log file if present, otherwise use in-memory ring buffer
    char *disk_log = read_text(VFS_SD, LOG_PATH, 512 * 1024);
    const char *payload = (disk_log && disk_log[0]) ? disk_log : app_log_tail();
    if (!payload || !payload[0]) payload = "[OunceVault log empty]\n";

    bool ok = write_text(VFS_SD, sd_path, payload);
    free(disk_log);
    if (!ok) {
        snprintf(out_msg, msgn, "Failed to write %s/%s (%s).", OV_LOGS_DISPLAY_DIR, fname, vfs_last_error());
        app_log("save_log write failed: %s", out_msg);
        return false;
    }

    snprintf(out_msg, msgn, "Saved log to %s/%s", OV_LOGS_DISPLAY_DIR, fname);
    app_log("Exported log to %s/%s", OV_LOGS_DISPLAY_DIR, fname);
    return true;
}

static bool rmtree_safe(const char *path) {
    if (ov_path_is_delete_protected(path, NULL, 0)) return false;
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
    if (nup_path && ov_path_is_delete_protected(nup_path, err, errn)) return false;
    if (!nup_path || !(ov_can_delete_path(nup_path) || ov_is_root_user_nand_child(nup_path))) {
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
    bool any = false;
    for (int i = 0; i < 64; i++) {
        char part[540];
        snprintf(part, sizeof(part), "%s.%02d", nup_path, i);
        if (unlink(part) == 0) any = true;
        else break;
    }
    if (!any) {
        snprintf(err, errn, "Source dump not found at %s.", nup_path);
        return false;
    }
    return true;
}


bool ov_nup_home_free_for(bool to_sd, uint64_t *out_free) {
    if (!out_free) return false;
    *out_free = 0;
    if (!g_ss_inited) return false;
    int64_t fb = -1;
    char err[128] = "";
    if (!home_where_ready(to_sd ? HOME_SD : HOME_NAND, &fb, err, sizeof(err)) || fb < 0) return false;
    *out_free = (uint64_t)fb;
    return true;
}

bool ov_nup_nand_home_free(uint64_t *out_free) {
    return ov_nup_home_free_for(false, out_free);
}

bool ov_nup_install_stream_to_home(struct NupStream *stream,
                                   OvNupProgressFn cb, void *ctx,
                                   char *out_msg, size_t msgn) {
    return ov_nup_install_stream_to_home_target(stream, false, cb, ctx, out_msg, msgn);
}

static void sw1_stream_on_prepared(void *ctx) {
    nup_stream_mark_prepared((NupStream *)ctx);
}

bool ov_nup_install_stream_to_home_target(struct NupStream *stream, bool to_sd,
                                         OvNupProgressFn cb, void *ctx,
                                         char *out_msg, size_t msgn) {
    if (!g_ss_inited || !stream) {
        snprintf(out_msg, msgn, "Installer engine not ready or null stream.");
        if (stream) nup_stream_fail(stream, out_msg);
        return false;
    }
#ifdef OV_SWITCH1
    if (ov_nup_format_from_name(stream->name) == OV_DUMP_NUP) {
        snprintf(out_msg, msgn, "Switch 2 .nup format is not supported on Switch 1. Use .nsp, .nsz, .xci, or .xcz.");
        nup_stream_fail(stream, out_msg);
        return false;
    }
#endif

    ov_ss_reset_cancel();
    g_prog_cb = cb;
    g_prog_ctx = ctx;

    plat_signature_plugin_install();
    home_prebuild_cleanup_orphans();

    Library lib;
    memset(&lib, 0, sizeof(lib));
    lib_load(&lib);

    char keys_path[OV_KEYSCAN_PATH_MAX];
    find_keys_path(keys_path, sizeof(keys_path));

    bool ok = false;
    char err[400] = "";
    char dir[SS_PATH_MAX + 32] = "";
    char exefs[SS_PATH_MAX + 80] = "";
    char romfs[SS_PATH_MAX + 80] = "";
    char stub[96] = "";
    HomePrebuild *pb = NULL;
    const HomeWhere where = to_sd ? HOME_SD : HOME_NAND;
    const char *where_label = to_sd ? "SD Card (HOME)" : "System Memory (NAND)";

    if (lib.journal_pending) {
        snprintf(out_msg, msgn, "Unfinished switch journal pending. Clear journal before streaming.");
        nup_stream_fail(stream, out_msg);
        goto done;
    }

    // Switch 1 container streaming (.nsp / .nsz / .xci / .xcz):
    // Install original NCAs directly into NCM in a single offset-sorted forward pass.
    if (ov_nup_format_from_name(stream->name) != OV_DUMP_NUP) {
        nup_stream_set_non_nup(stream, true);
        if (!keys_path[0]) {
            snprintf(out_msg, msgn,
                     "prod.keys not found. Place your console keys at %s and try again.",
                     OV_DEFAULT_KEYS_DISPLAY);
            nup_stream_fail(stream, out_msg);
            goto done;
        }
        HomeTarget st_target;
        memset(&st_target, 0, sizeof(st_target));
        st_target.where = where;
        st_target.files = HOME_FILES_DUMP;
        st_target.stub_package = false;

        HomeInstall hres;
        memset(&hres, 0, sizeof(hres));
        HomeStreamKind skind = HOME_STREAM_BASE;

        plat_keep_awake(true);
        ok = home_stream_install(nup_stream_read, stream, nup_stream_size(stream), stream->name,
                                 keys_path, &st_target, sw1_stream_on_prepared, stream,
                                 ss_progress_bridge, &hres, &skind, err, sizeof(err));
        plat_keep_awake(false);

        if (!ok) {
            const char *se = nup_stream_error(stream);
            const char *msg = (se && se[0]) ? se : (err[0] ? err : "Switch 1 stream install failed.");
            snprintf(out_msg, msgn, "%.390s", msg);
            nup_stream_fail(stream, out_msg);
            app_log("USB Direct Stream (Switch 1) failed (%s): %s", stream->name, out_msg);
            goto done;
        }

        char bl_note[96] = "";
        ov_blacklist_auto_clear_on_install(bl_note, sizeof(bl_note));
        char sz[32];
        fmt_bytes(hres.bytes, sz, sizeof(sz));
        const char *actual_where = (hres.where == HOME_SD) ? "SD Card (HOME)" : "System Memory (NAND)";

        if (skind == HOME_STREAM_UPDATE) {
            snprintf(out_msg, msgn, "Direct-streamed update v%u for %s (%016llX, %s) to %s!%s%s",
                     hres.version,
                     hres.name[0] ? hres.name : "game",
                     (unsigned long long)hres.app_id, sz, actual_where,
                     bl_note[0] ? " " : "", bl_note);
        } else if (skind == HOME_STREAM_DLC) {
            snprintf(out_msg, msgn, "Direct-streamed %d DLC (%s) onto %016llX (%s)!%s%s",
                     hres.dlc, sz, (unsigned long long)hres.app_id, actual_where,
                     bl_note[0] ? " " : "", bl_note);
        } else {
            char dlc_note[48] = "";
            if (hres.dlc > 0) snprintf(dlc_note, sizeof(dlc_note), " (+%d DLC)", hres.dlc);
            snprintf(out_msg, msgn, "Direct-streamed %s (%016llX %s, %s%s) to HOME on %s!%s%s",
                     hres.name[0] ? hres.name : "Game",
                     (unsigned long long)hres.app_id,
                     hres.display_version[0] ? hres.display_version : "v0",
                     sz, dlc_note, actual_where,
                     bl_note[0] ? " " : "", bl_note);
        }
        app_log("USB Direct Stream (Switch 1) -> %s: %s", actual_where, out_msg);
        goto done;
    }

    ConvertPlan plan;
    memset(&plan, 0, sizeof(plan));
    if (!convert_plan_stream(&lib, stream, &plan, err, sizeof(err))) {
        snprintf(out_msg, msgn, "%.390s", err[0] ? err : "Failed to plan streamed .nup.");
        nup_stream_fail(stream, out_msg);
        goto done;
    }
    if (plan.count != 1) {
        snprintf(out_msg, msgn, "Direct USB stream supports single-program .nup files (found %d).", plan.count);
        nup_stream_fail(stream, out_msg);
        goto done;
    }

    const ConvertProgram *c = &plan.programs[0];
    if (!c->romfs_size || !c->code_image_size) {
        snprintf(out_msg, msgn, "Streamed .nup is missing RomFS or ExeFS.");
        nup_stream_fail(stream, out_msg);
        goto done;
    }

    // Direct USB-C streaming writes the RomFS straight into the HOME placeholder
    // (NAND or SD Card content storage, chosen by `where`)
    // (convert_run_stream(..., direct_home = true) -> home_prebuild_write). Nothing of the
    // game data is staged on the SD card, so the SD check must only cover the small ExeFS /
    // control files, exactly as nup_home_install() does for a .nup already on the card.
    // convert_plan_stream() leaves plan.direct false, and checking before setting it made
    // convert_blocker() demand the whole RomFS on SD.
    plan.direct = true;
    const char *why = convert_blocker(&lib, &plan, 0, false);
    if (why) {
        snprintf(out_msg, msgn, "%.390s", why);
        nup_stream_fail(stream, out_msg);
        goto done;
    }

    int64_t free_b = -1;
    if (!home_where_ready(where, &free_b, err, sizeof(err))) {
        snprintf(out_msg, msgn, "%s: %.360s", where_label, err[0] ? err : "storage is not available.");
        nup_stream_fail(stream, out_msg);
        goto done;
    }
    uint64_t need = home_prebuild_need(c->romfs_size, home_prebuild_code_room(c->code_image_size));
    if (free_b >= 0 && (uint64_t)free_b < need + OV_SPACE_HEADROOM) {
        char need_s[32], free_s[32];
        fmt_bytes((int64_t)(need + OV_SPACE_HEADROOM), need_s, sizeof(need_s));
        fmt_bytes(free_b, free_s, sizeof(free_s));
        snprintf(out_msg, msgn, "Not enough space on %s: need %s, have %s free.", where_label, need_s, free_s);
        nup_stream_fail(stream, out_msg);
        goto done;
    }

    snprintf(dir, sizeof(dir), "%s/%016llx", GAMES_DIR, (unsigned long long)c->program_id);
    if (c->library < 0 && vfs_stat(VFS_SD, dir, NULL, NULL) == 0) {
        vfs_rmtree(VFS_SD, dir);
    }
    snprintf(exefs, sizeof(exefs), "%s/exefs.nsp", dir);
    snprintf(romfs, sizeof(romfs), "%s/romfs.bin", dir);

    pb = home_prebuild_start(where, c->program_id, c->romfs_size,
                             home_prebuild_code_room(c->code_image_size), err, sizeof(err));
    if (!pb) {
        snprintf(out_msg, msgn, "%.390s", err[0] ? err : "Failed to allocate the HOME placeholder.");
        nup_stream_fail(stream, out_msg);
        goto done;
    }

    ConvertResult cres;
    memset(&cres, 0, sizeof(cres));

    plat_keep_awake(true);
    set_sub_progress(0.00f, 0.90f);
    if (!convert_run_stream(&lib, &plan, 0, false, keys_path, stream,
                            home_prebuild_write, pb, true, ss_sub_progress, &cres, err, sizeof(err))) {
        plat_keep_awake(false);
        const char *pe = home_prebuild_error(pb);
        snprintf(out_msg, msgn, "%.390s", (pe && pe[0]) ? pe : (err[0] ? err : "Stream conversion failed."));
        nup_stream_fail(stream, out_msg);
        goto done;
    }
    if (!home_prebuild_finish_data(pb, err, sizeof(err))) {
        plat_keep_awake(false);
        snprintf(out_msg, msgn, "%.390s", err[0] ? err : "Failed to finalize the HOME placeholder.");
        nup_stream_fail(stream, out_msg);
        goto done;
    }

    NupHomeStyle style;
    memset(&style, 0, sizeof(style));
    style.program_content_id = home_prebuild_content_id(pb);
    set_sub_progress(0.90f, 0.94f);
    if (!nupkg_build_reader(nup_stream_read, stream, nup_stream_size(stream), stream->name,
                            &style, stub, sizeof(stub), ss_sub_progress, err, sizeof(err))) {
        plat_keep_awake(false);
        snprintf(out_msg, msgn, "%.390s", err[0] ? err : "Failed to build HOME stub package from stream.");
        nup_stream_fail(stream, out_msg);
        goto done;
    }

    HomeTarget t;
    memset(&t, 0, sizeof(t));
    t.where = where;
    t.files = HOME_FILES_LIBRARY;
    /* Same as nup_home_install(): inert for HOME_FILES_LIBRARY (stub_package only matters
       for HOME_FILES_DUMP), kept identical so both install paths behave the same. */
    t.stub_package = (where == HOME_SD);
    t.exefs = exefs;
    t.romfs = romfs;
    t.prebuild = pb;

    HomeInstall hres;
    memset(&hres, 0, sizeof(hres));
    set_sub_progress(0.94f, 1.00f);
    ok = home_install(stub, NULL, keys_path, &t, NULL, 0, ss_sub_progress, &hres, err, sizeof(err));
    plat_keep_awake(false);

    if (!ok) {
        snprintf(out_msg, msgn, "%.390s", err[0] ? err : "HOME installation failed.");
        nup_stream_fail(stream, out_msg);
        goto done;
    }

    char bl_note[96] = "";
    ov_blacklist_auto_clear_on_install(bl_note, sizeof(bl_note));

    char sz[32];
    fmt_bytes(hres.bytes, sz, sizeof(sz));
    snprintf(out_msg, msgn, "Direct-streamed %s (%016llX, %s) to HOME on %s!%s%s",
             hres.name[0] ? hres.name : cres.name,
             (unsigned long long)hres.app_id, sz, where_label,
             bl_note[0] ? " " : "", bl_note);
    if (plan.addons > 0) {
        /* Direct streaming writes the game RomFS straight into HOME in one forward pass.
           Bundled add-ons are separate contents that home_dlc_add() installs from a .nup
           file on storage, which a stream does not leave behind, so they are not installed. */
        size_t used = strlen(out_msg);
        if (used < msgn)
            snprintf(out_msg + used, msgn - used,
                     " WARNING: %d bundled DLC add-on(s) in this .nup were NOT installed. Copy the .nup to user:/project_spider/ and install it from the NUP tab to add them.",
                     plan.addons);
        app_log("USB Direct Stream: %d bundled DLC add-on(s) were not installed (streaming installs the game only)", plan.addons);
    }
    app_log("USB Direct Stream -> %s: %s", where_label, out_msg);

done:
    nup_stream_drain(stream);
    if (pb) home_prebuild_destroy(pb, true);
    if (stub[0]) vfs_delete(VFS_SD, stub);
    if (dir[0] && vfs_stat(VFS_SD, dir, NULL, NULL) == 0) vfs_rmtree(VFS_SD, dir);
    lib_free(&lib);
    g_prog_cb = NULL;
    g_prog_ctx = NULL;
    return ok;
}

#else
// Host PC preview stubs
bool ov_nup_is_nup_name(const char *name) {
    if (!name) return false;
    const char *dot = strrchr(name, '.');
    return dot && strcasecmp(dot, ".nup") == 0;
}
bool ov_nup_is_dump_name(const char *name) {
    if (!name) return false;
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    return strcasecmp(dot, ".nup") == 0 || strcasecmp(dot, ".nsp") == 0 ||
           strcasecmp(dot, ".nsz") == 0 || strcasecmp(dot, ".xci") == 0 ||
           strcasecmp(dot, ".xcz") == 0;
}
bool ov_nup_init(OvNupState *st) { memset(st, 0, sizeof(*st)); st->engine_ready = true; st->keys_present = true; return true; }
void ov_nup_exit(void) {}
bool ov_nup_refresh_keys(OvNupState *st, bool force) { (void)st; (void)force; return false; }
void ov_nup_scan(OvNupState *st, bool user_mounted) { (void)st; (void)user_mounted; }
void ov_nup_preflight(const OvNupState *st, const char *p, OvPreflight *out) {
    (void)st;
    memset(out, 0, sizeof(*out));
    out->ready = true;
    out->format = ov_nup_format_from_name(p);
    out->has_base = true;
    out->space_ok = true;
    out->keys_ok = true;
    out->headroom_bytes = OV_SPACE_HEADROOM;
    snprintf(out->content_type, sizeof(out->content_type), "Base Game");
    snprintf(out->storage_label, sizeof(out->storage_label), "System Memory (NAND)");
}
bool ov_nup_deploy_plugin(OvNupState *st, char *msg, size_t msgn) { (void)st; snprintf(msg, msgn, "Host preview"); return true; }
bool ov_nup_install_to_home(OvNupState *st, int idx, OvNupProgressFn cb, void *ctx, bool *nr, char *m, size_t mn) {
    (void)st; (void)idx; (void)cb; (void)ctx; if (nr) *nr = false; snprintf(m, mn, "Host preview"); return true;
}
bool ov_nup_install_path_to_home(OvNupState *st, const char *p, OvNupProgressFn cb, void *ctx, bool *nr, char *m, size_t mn) {
    (void)st; (void)p; (void)cb; (void)ctx; if (nr) *nr = false; snprintf(m, mn, "Host preview"); return true;
}
bool ov_nup_install_path_to_home_target(OvNupState *st, const char *p, bool to_sd, OvNupProgressFn cb, void *ctx, bool *nr, char *m, size_t mn) {
    (void)to_sd; return ov_nup_install_path_to_home(st, p, cb, ctx, nr, m, mn);
}
void ov_nup_preflight_target(const OvNupState *st, const char *p, bool to_sd, OvPreflight *out) {
    ov_nup_preflight(st, p, out);
    snprintf(out->storage_label, sizeof(out->storage_label), "%s", to_sd ? "SD Card (HOME)" : "System Memory (NAND)");
}
bool ov_nup_home_remove(OvNupState *st, int idx, char *m, size_t mn) { (void)st; (void)idx; snprintf(m, mn, "Host preview"); return true; }
bool ov_nup_home_repair(OvNupState *st, int idx, char *m, size_t mn) { (void)st; (void)idx; snprintf(m, mn, "Host preview"); return true; }
bool ov_nup_clear_journal(OvNupState *st, char *m, size_t mn) { (void)st; snprintf(m, mn, "Host preview"); return true; }
bool ov_nup_delete_source(const char *p, char *e, size_t en) { (void)p; snprintf(e, en, "Host preview"); return true; }
const char *ov_nup_get_log(void) { return "[Host preview] OunceVault log ready.\n"; }
bool ov_nup_save_log(char *op, size_t pn, char *om, size_t mn) {
    if (op && pn) snprintf(op, pn, "%s/ouncevault_preview.log", OV_LOGS_DISPLAY_DIR);
    snprintf(om, mn, "Host preview");
    return true;
}
#endif
