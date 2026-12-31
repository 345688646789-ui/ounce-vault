#include "ov_fwd.h"
#include "ov_keyscan.h"
#include "nsp_core.h"
#include "embedded_loader.h"
#include "ov_blacklist.h"

// seedswap_engine headers for Switch 2 donor harvesting & direct HOME installation
#include "platform.h"
#include "util.h"
#include "hosts.h"
#include "home.h"

#include <switch.h>
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static bool ends_ci(const char *s, const char *suf) {
    if (!s || !suf) return false;
    size_t ls = strlen(s), lf = strlen(suf);
    return ls > lf && strcasecmp(s + ls - lf, suf) == 0;
}

static int app_cmp(const void *a, const void *b) {
    return strcasecmp(((const OvFwdApp *)a)->sd_path, ((const OvFwdApp *)b)->sd_path);
}

static uint64_t fnv1a(const char *s, uint64_t h) {
    while (*s) { h ^= (unsigned char)*s++; h *= 1099598103934665603ULL; }
    return h;
}

static void mkdir_p_sd(const char *path) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    size_t off = strncmp(tmp, "sdmc:/", 6) == 0 ? 6 : 0;
    for (char *p = tmp + off; *p; p++) {
        if (*p == '/') { *p = 0; mkdir(tmp, 0777); *p = '/'; }
    }
    mkdir(tmp, 0777);
}

static uint32_t fwd_rd32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t fwd_rd64_le(const uint8_t *p) {
    return (uint64_t)fwd_rd32_le(p) | ((uint64_t)fwd_rd32_le(p + 4) << 32);
}

static void fwd_copy_trimmed(const uint8_t *src, size_t src_len, char *dst, size_t dst_cap) {
    if (!dst || dst_cap == 0) return;
    dst[0] = 0;
    if (!src || src_len == 0) return;
    size_t nul = 0;
    while (nul < src_len && src[nul] != 0) nul++;
    size_t s = 0;
    while (s < nul && isspace((unsigned char)src[s])) s++;
    size_t e = nul;
    while (e > s && isspace((unsigned char)src[e - 1])) e--;
    size_t len = e - s;
    if (len >= dst_cap) len = dst_cap - 1;
    while (len > 0 && (src[s + len] & 0xC0u) == 0x80u) len--;
    if (len > 0) memcpy(dst, src + s, len);
    dst[len] = 0;
}

// Parse NRO0 / ASET / NACP metadata directly via VFS_SD (no fopen/fseek/ftell, no JPEG icon alloc).
static void fill_meta_vfs(OvFwdApp *a) {
    if (!a) return;
    a->valid_nro = false;
    a->has_icon = false;
    snprintf(a->title, sizeof(a->title), "%.255s", a->file);
    a->author[0] = 0;
    a->version[0] = 0;

    if (!a->sd_path[0] || a->size < 0x80ULL || a->size > (256ULL << 20)) return;

    VfsFile *f = vfs_open(VFS_SD, a->sd_path, false);
    if (!f) return;

    uint8_t hdr[0x80];
    size_t got = 0;
    if (vfs_read(f, 0, hdr, sizeof(hdr), &got) != 0 || got != sizeof(hdr) ||
        memcmp(hdr + 0x10, "NRO0", 4) != 0) {
        vfs_close(f);
        return;
    }

    uint32_t nro_size = fwd_rd32_le(hdr + 0x18);
    if (nro_size < 0x80u || (uint64_t)nro_size > a->size) {
        vfs_close(f);
        return;
    }

    a->valid_nro = true;
    snprintf(a->author, sizeof(a->author), "Homebrew");
    snprintf(a->version, sizeof(a->version), "1.0.0");

    if ((uint64_t)nro_size + 0x38ULL <= a->size) {
        uint8_t aset[0x38];
        got = 0;
        if (vfs_read(f, (int64_t)nro_size, aset, sizeof(aset), &got) == 0 &&
            got == sizeof(aset) && memcmp(aset, "ASET", 4) == 0) {
            uint64_t icon_off = fwd_rd64_le(aset + 0x08);
            uint64_t icon_sz  = fwd_rd64_le(aset + 0x10);
            uint64_t nacp_off = fwd_rd64_le(aset + 0x18);
            uint64_t nacp_sz  = fwd_rd64_le(aset + 0x20);
            uint64_t rem = a->size - (uint64_t)nro_size;

            if (icon_sz > 0 && icon_off <= rem && icon_sz <= rem - icon_off) {
                a->has_icon = true;
            }
            if (nacp_sz >= 0x3070ULL && nacp_off <= rem && nacp_sz <= rem - nacp_off) {
                uint8_t *nacp = (uint8_t *)malloc(0x3070u);
                if (nacp) {
                    got = 0;
                    if (vfs_read(f, (int64_t)((uint64_t)nro_size + nacp_off), nacp, 0x3070u, &got) == 0 &&
                        got == 0x3070u) {
                        for (size_t i = 0; i < 16u; i++) {
                            char tmp[256];
                            fwd_copy_trimmed(nacp + i * 0x300u, 0x200u, tmp, sizeof(tmp));
                            if (tmp[0]) { snprintf(a->title, sizeof(a->title), "%.255s", tmp); break; }
                        }
                        for (size_t i = 0; i < 16u; i++) {
                            char tmp[128];
                            fwd_copy_trimmed(nacp + i * 0x300u + 0x200u, 0x100u, tmp, sizeof(tmp));
                            if (tmp[0]) { snprintf(a->author, sizeof(a->author), "%.127s", tmp); break; }
                        }
                        {
                            char tmp[32];
                            fwd_copy_trimmed(nacp + 0x3060u, 0x10u, tmp, sizeof(tmp));
                            if (tmp[0]) snprintf(a->version, sizeof(a->version), "%.31s", tmp);
                        }
                    }
                    free(nacp);
                }
            }
        }
    }
    vfs_close(f);
}

bool ov_fwd_inspect_nro(const char *fs_path, OvFwdApp *out) {
    if (!fs_path || !out) return false;
    memset(out, 0, sizeof(*out));
    snprintf(out->path, sizeof(out->path), "%.511s", fs_path);

    if (strncmp(fs_path, "sdmc:", 5) == 0) {
        const char *rel = fs_path + 5;
        if (*rel == '/') snprintf(out->sd_path, sizeof(out->sd_path), "%.511s", rel);
        else snprintf(out->sd_path, sizeof(out->sd_path), "/%.510s", rel);
    } else if (fs_path[0] == '/') {
        snprintf(out->sd_path, sizeof(out->sd_path), "%.511s", fs_path);
    } else {
        snprintf(out->sd_path, sizeof(out->sd_path), "/%.510s", fs_path);
    }

    const char *slash = strrchr(fs_path, '/');
    snprintf(out->file, sizeof(out->file), "%.255s", slash ? slash + 1 : fs_path);

    bool is_dir = false;
    int64_t sz = 0;
    if (vfs_stat(VFS_SD, out->sd_path, &is_dir, &sz) != 0 || is_dir || sz < 0x80) return false;
    out->size = (uint64_t)sz;
    out->has_spaces = strchr(out->sd_path, ' ') != NULL;
    fill_meta_vfs(out);
    return out->valid_nro;
}

static bool skip_switch_subdir(const char *name) {
    if (!name || !name[0] || name[0] == '.') return true;
    static const char *const SKIP[] = {
        "seedswap", "forwarders", "logs", "assets", "cores", "downloads",
        "thumbnails", "savestates", "saves", "shaders", "cheats",
        "overlays", "themes", "db", "cache", "tmp", "temp", "backup", "backups",
    };
    for (size_t i = 0; i < sizeof(SKIP) / sizeof(SKIP[0]); i++) {
        if (strcasecmp(name, SKIP[i]) == 0) return true;
    }
    return false;
}

static void add_app_vfs(OvFwdState *fs, const char *sd_dir, const char *name, int64_t size) {
    if (!fs || fs->count >= OV_MAX_FWD_APPS || size < 0x80) return;
    OvFwdApp *a = &fs->apps[fs->count];
    memset(a, 0, sizeof(*a));
    int n1 = snprintf(a->sd_path, sizeof(a->sd_path), "%s/%s", sd_dir, name);
    int n2 = snprintf(a->path, sizeof(a->path), "sdmc:%s/%s", sd_dir, name);
    if (n1 <= 0 || (size_t)n1 >= sizeof(a->sd_path) || n2 <= 0 || (size_t)n2 >= sizeof(a->path)) return;
    snprintf(a->file, sizeof(a->file), "%.255s", name);
    a->size = (uint64_t)size;
    a->has_spaces = strchr(a->sd_path, ' ') != NULL;
    fill_meta_vfs(a);
    fs->count++;
}

// Iterative directory walk over VFS_SD. vfs_list() reads and immediately closes FsDir before
// any .nro file is opened, avoiding concurrent FsDir/FsFile handles and deep stack frames.
#define OV_FWD_SCAN_DEPTH   3
#define OV_FWD_SCAN_STACK   64
#define OV_FWD_MAX_DIRS     128

typedef struct {
    char sd[512];
    int depth;
} FwdScanFrame;

static void scan_switch_vfs(OvFwdState *fs, const char *root_sd) {
    if (!fs || !root_sd) return;
    FwdScanFrame *stack = (FwdScanFrame *)malloc(sizeof(FwdScanFrame) * OV_FWD_SCAN_STACK);
    if (!stack) return;

    snprintf(stack[0].sd, sizeof(stack[0].sd), "%.511s", root_sd);
    stack[0].depth = 0;
    int sp = 1;
    int visited = 0;

    while (sp > 0 && visited < OV_FWD_MAX_DIRS && fs->count < OV_MAX_FWD_APPS) {
        FwdScanFrame cur = stack[--sp];
        visited++;

        VfsEntry *ents = NULL;
        int count = 0;
        if (vfs_list(VFS_SD, cur.sd, &ents, &count) != 0 || !ents || count <= 0) {
            free(ents);
            continue;
        }

        for (int i = 0; i < count && fs->count < OV_MAX_FWD_APPS; i++) {
            const char *name = ents[i].name;
            if (!name[0] || name[0] == '.') continue;
            if (ents[i].is_dir) {
                if (cur.depth + 1 > OV_FWD_SCAN_DEPTH) continue;
                if (sp >= OV_FWD_SCAN_STACK) continue;
                if (skip_switch_subdir(name)) continue;
                int n = snprintf(stack[sp].sd, sizeof(stack[sp].sd), "%s/%s", cur.sd, name);
                if (n > 0 && (size_t)n < sizeof(stack[sp].sd)) {
                    stack[sp].depth = cur.depth + 1;
                    sp++;
                }
            } else if (ends_ci(name, ".nro")) {
                add_app_vfs(fs, cur.sd, name, ents[i].size);
            }
        }
        free(ents);
    }

    free(stack);
}

static bool read_donor_vfs(const char *sd_path, NspNpdmInfo *info) {
    if (!sd_path || !info) return false;
    bool is_dir = false;
    int64_t sz = 0;
    if (vfs_stat(VFS_SD, sd_path, &is_dir, &sz) != 0 || is_dir || sz < 0x80 || sz > (int64_t)NSP_MAX_NPDM_SIZE) {
        return false;
    }
    VfsFile *f = vfs_open(VFS_SD, sd_path, false);
    if (!f) return false;
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    size_t got = 0;
    bool ok = buf && vfs_read(f, 0, buf, (size_t)sz, &got) == 0 && got == (size_t)sz;
    vfs_close(f);
    if (ok) ok = nsp_inspect_npdm(buf, got, info, NULL, 0);
    free(buf);
    return ok;
}

static bool sibling_codeinfo_ok_vfs(const char *npdm_sd_path) {
    char ci[540];
    snprintf(ci, sizeof(ci), "%.511s", npdm_sd_path);
    char *slash = strrchr(ci, '/');
    if (!slash) return false;
    snprintf(slash + 1, sizeof(ci) - (size_t)(slash + 1 - ci), "codeinfo.bin");
    bool is_dir = false;
    int64_t sz = 0;
    return vfs_stat(VFS_SD, ci, &is_dir, &sz) == 0 && !is_dir && sz == 0x1a4;
}

static void add_donor_vfs(OvFwdState *fs, const char *sd_path, const char *label, bool in_hosts_dir) {
    if (!fs || !sd_path || fs->donor_count >= OV_MAX_DONORS) return;
    char fs_path[512];
    if (sd_path[0] == '/') snprintf(fs_path, sizeof(fs_path), "sdmc:%.506s", sd_path);
    else snprintf(fs_path, sizeof(fs_path), "sdmc:/%.505s", sd_path);

    for (int i = 0; i < fs->donor_count; i++) {
        if (strcmp(fs->donors[i].path, fs_path) == 0) return;
    }
    NspNpdmInfo info;
    memset(&info, 0, sizeof(info));
    if (!read_donor_vfs(sd_path, &info)) return;

    OvDonor *d = &fs->donors[fs->donor_count++];
    memset(d, 0, sizeof(*d));
    snprintf(d->path, sizeof(d->path), "%.511s", fs_path);
    snprintf(d->label, sizeof(d->label), "%.95s", label);
    d->host_pid = info.host_pid;
    d->pid_min = info.pid_min;
    d->pid_max = info.pid_max;
    d->sw2 = (info.host_pid >> 56) == 0x04;
    d->has_codeinfo = in_hosts_dir && sibling_codeinfo_ok_vfs(sd_path);
}

static void scan_hosts_vfs(OvFwdState *fs, const char *hosts_sd_dir, bool is_engine_hosts) {
    if (!fs || !hosts_sd_dir || !hosts_sd_dir[0]) return;
    VfsEntry *ents = NULL;
    int count = 0;
    if (vfs_list(VFS_SD, hosts_sd_dir, &ents, &count) != 0 || !ents || count <= 0) {
        free(ents);
        return;
    }
    for (int i = 0; i < count && fs->donor_count < OV_MAX_DONORS; i++) {
        const char *name = ents[i].name;
        if (!ents[i].is_dir || !name[0] || name[0] == '.') continue;
        char p[512], lbl[96];
        snprintf(p, sizeof(p), "%.380s/%.110s/main.npdm", hosts_sd_dir, name);
        snprintf(lbl, sizeof(lbl), "host %.80s", name);
        add_donor_vfs(fs, p, lbl, is_engine_hosts);
    }
    free(ents);
}

static bool write_vfs_blob(const char *sd_path, const void *data, size_t n) {
    if (vfs_create(VFS_SD, sd_path, (int64_t)n) != 0) return false;
    VfsFile *f = vfs_open(VFS_SD, sd_path, true);
    if (!f) return false;
    bool ok = (vfs_write(f, 0, data, n) == 0 && vfs_flush(f) == 0);
    vfs_close(f);
    return ok;
}

// Auto-harvest Switch 2 (04...) RSA-3072 main.npdm + 0x1a4 codeinfo.bin from installed console titles
// via fsp-ldr (plat_read_program_policy) into HOSTS_DIR. Only invoked explicitly on Y press.
int ov_fwd_harvest_console_donors(int max_harvest) {
#ifdef OV_SWITCH1
    (void)max_harvest;
    return 0;
#endif
    if (max_harvest <= 0) max_harvest = 3;
    uint64_t *ids = NULL;
    int n = apps_ids(&ids);
    if (n <= 0 || !ids) { free(ids); return 0; }

    int harvested = 0;
    int probed = 0;
    const int MAX_PROBES = 24;

    // Two passes: prefer real non-SeedSwap Switch 2 titles first, then our own HOME installs
    for (int pass = 0; pass < 2 && harvested < max_harvest && probed < MAX_PROBES; pass++) {
        bool want_ours = (pass == 1);
        for (int i = 0; i < n && harvested < max_harvest && probed < MAX_PROBES; i++) {
            uint64_t id = ids[i];
            if ((id >> 56) != 0x04) continue;
            if (home_is_ours(id) != want_ours) continue;

            char dir[160], npdm_p[200], ci_p[200], ini_p[200];
            snprintf(dir, sizeof(dir), "%s/%016llx", HOSTS_DIR, (unsigned long long)id);
            snprintf(npdm_p, sizeof(npdm_p), "%s/main.npdm", dir);
            snprintf(ci_p, sizeof(ci_p), "%s/codeinfo.bin", dir);

            int64_t sz1 = 0, sz2 = 0;
            bool is_dir = false;
            if (vfs_stat(VFS_SD, npdm_p, &is_dir, &sz1) == 0 && !is_dir && sz1 >= 0x80 &&
                vfs_stat(VFS_SD, ci_p, &is_dir, &sz2) == 0 && !is_dir && sz2 == 0x1a4) {
                continue;
            }

            probed++;
            uint8_t *npdm = NULL;
            size_t nn = 0;
            uint8_t info[0x1a4];
            memset(info, 0, sizeof(info));
            if (plat_read_program_policy(id, &npdm, &nn, info) != 0 || !npdm) {
                free(npdm);
                continue;
            }

            char why[160] = "";
            bool ok = (npdm_acid_key_bits(npdm, nn) == 3072u) &&
                      npdm_host_ok(npdm, nn, id, info, sizeof(info), why, sizeof(why));
            if (ok) {
                if (mkdirs(VFS_SD, dir) &&
                    write_vfs_blob(ci_p, info, sizeof(info)) &&
                    write_vfs_blob(npdm_p, npdm, nn)) {
                    snprintf(ini_p, sizeof(ini_p), "%s/host.ini", dir);
                    char ini_buf[256];
                    snprintf(ini_buf, sizeof(ini_buf), "name=Switch 2 Title %016llX\nnpdm_from=%s\n",
                             (unsigned long long)id,
                             want_ours ? "HOME install" : "the console");
                    write_vfs_blob(ini_p, ini_buf, strlen(ini_buf));
                    harvested++;
                    app_log("Forwarder: harvested Switch 2 donor %016llx (%zu B)",
                            (unsigned long long)id, nn);
                }
            } else {
                app_log("Forwarder: skipped %016llx as donor (%s)", (unsigned long long)id,
                        why[0] ? why : "not RSA-3072");
            }
            free(npdm);
        }
    }

    free(ids);
    return harvested;
}

void ov_fwd_rescan_donors(OvFwdState *fs) {
    if (!fs) return;
    fs->donor_count = 0;
    fs->donor_sel = 0;

    // 1. Active seedswap_engine HOSTS_DIR first (guarantees codeinfo.bin match for home_install)
    const char *eng = (HOSTS_DIR[0] != 0) ? HOSTS_DIR : "/switch/seedswap/hosts";
    scan_hosts_vfs(fs, eng, true);

    // 2. Standard fallback host directories
    if (strcmp(eng, "/switch/seedswap/hosts") != 0) scan_hosts_vfs(fs, "/switch/seedswap/hosts", false);
    if (strcmp(eng, "/seedswap/hosts") != 0) scan_hosts_vfs(fs, "/seedswap/hosts", false);
    add_donor_vfs(fs, "/switch/ouncevault/main.npdm", "switch/ouncevault/main.npdm", false);
    add_donor_vfs(fs, "/switch/sw2-nro-forwarder/main.npdm", "sw2-nro-forwarder/main.npdm", false);

    // Prefer Switch 2 donor WITH codeinfo.bin in HOSTS_DIR, then any Switch 2 donor
    for (int i = 0; i < fs->donor_count; i++) {
        if (fs->donors[i].sw2 && fs->donors[i].has_codeinfo) {
            fs->donor_sel = i;
            return;
        }
    }
    for (int i = 0; i < fs->donor_count; i++) {
        if (fs->donors[i].sw2) {
            fs->donor_sel = i;
            return;
        }
    }
}

void ov_fwd_scan(OvFwdState *fs) {
    if (!fs) return;
    memset(fs, 0, sizeof(*fs));
    fs->scanned = true;

    {
        bool is_dir = false;
        int64_t hb_sz = 0;
        if (vfs_stat(VFS_SD, "/hbmenu.nro", &is_dir, &hb_sz) == 0 && !is_dir && hb_sz >= 0x80 &&
            fs->count < OV_MAX_FWD_APPS) {
            OvFwdApp *a = &fs->apps[fs->count];
            memset(a, 0, sizeof(*a));
            snprintf(a->path, sizeof(a->path), "sdmc:/hbmenu.nro");
            snprintf(a->sd_path, sizeof(a->sd_path), "/hbmenu.nro");
            snprintf(a->file, sizeof(a->file), "hbmenu.nro");
            a->size = (uint64_t)hb_sz;
            fill_meta_vfs(a);
            fs->count++;
        }
    }

    scan_switch_vfs(fs, "/switch");
    if (fs->count > 1) qsort(fs->apps, (size_t)fs->count, sizeof(OvFwdApp), app_cmp);

    ov_fwd_rescan_donors(fs);

    VfsEntry *fents = NULL;
    int fcnt = 0;
    const char *fwd_sd = (strncmp(OV_FWD_DIR, "sdmc:", 5) == 0) ? (OV_FWD_DIR + 5) : OV_FWD_DIR;
    if (vfs_list(VFS_SD, fwd_sd, &fents, &fcnt) == 0 && fents) {
        for (int i = 0; i < fcnt; i++) {
            if (!fents[i].is_dir && ends_ci(fents[i].name, ".nsp")) fs->built_count++;
        }
        free(fents);
    }

    app_log("Forwarders: scanned %d .nro app(s), %d donor(s), %d built .nsp",
            fs->count, fs->donor_count, fs->built_count);
}

uint64_t ov_fwd_compute_tid(const OvDonor *dn, const char *sd_path, uint64_t salt) {
    uint64_t h = fnv1a(sd_path ? sd_path : "/hbmenu.nro", 1469598103934665603ULL ^ (salt * 0x9E3779B97F4A7C15ULL));
    uint64_t lo = dn ? dn->pid_min : NSP_SW2_PREF_MIN;
    uint64_t hi = dn ? dn->pid_max : NSP_SW2_PREF_MAX;
    if (lo > hi || hi < NSP_SW2_PID_MIN || lo > NSP_SW2_PID_MAX) {
        lo = NSP_SW2_PREF_MIN;
        hi = NSP_SW2_PREF_MAX;
    } else {
        uint64_t plo = lo > NSP_SW2_PREF_MIN ? lo : NSP_SW2_PREF_MIN;
        uint64_t phi = hi < NSP_SW2_PREF_MAX ? hi : NSP_SW2_PREF_MAX;
        if (plo <= phi) { lo = plo; hi = phi; }
    }
    lo = (lo + 0xFFFULL) & ~0xFFFULL;
    hi &= ~0xFFFULL;
    if (lo > hi) lo = hi;
    uint64_t span = ((hi - lo) >> 12) + 1;
    return lo + ((h % span) << 12);
}

typedef struct {
    OvFwdProgress cb;
    void *ctx;
    int pct_base;
    int pct_span;
} FwdProgBridge;

static FwdProgBridge g_fwd_prog;

static void nsp_prog_bridge(void *ctx, int pct, const char *stage) {
    FwdProgBridge *b = (FwdProgBridge *)ctx;
    if (!b || !b->cb) return;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    int mapped = b->pct_base + (pct * b->pct_span) / 100;
    b->cb(b->ctx, mapped, stage ? stage : "Building forwarder .nsp...");
}

static bool ss_fwd_progress(float frac, const char *stage) {
    if (!g_fwd_prog.cb) return true;
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    int mapped = g_fwd_prog.pct_base + (int)(frac * (float)g_fwd_prog.pct_span + 0.5f);
    if (mapped > 100) mapped = 100;
    g_fwd_prog.cb(g_fwd_prog.ctx, mapped, stage ? stage : "Installing forwarder to HOME...");
    return true;
}

bool ov_fwd_build_and_install(OvFwdState *fs, const OvFwdApp *a, const OvFwdOptions *opts,
                              const char *keys_path, OvFwdProgress cb, void *ctx,
                              bool *out_need_restart, uint64_t *out_tid,
                              char *out_nsp_path, size_t nsp_cap,
                              char *out_msg, size_t msgn) {
    if (out_need_restart) *out_need_restart = false;
    if (out_tid) *out_tid = 0;
    if (out_nsp_path && nsp_cap) out_nsp_path[0] = 0;
#ifdef OV_SWITCH1
    (void)fs; (void)a; (void)opts; (void)keys_path; (void)cb; (void)ctx;
    if (out_msg && msgn) snprintf(out_msg, msgn, "Switch 2 .nro Forwarders are not supported on Switch 1 (use hbmenu or sphaira).");
    return false;
#endif
    if (out_msg && msgn) out_msg[0] = 0;

    if (!fs || !a || !opts) {
        snprintf(out_msg, msgn, "Internal error: missing forwarder parameters.");
        return false;
    }
    if (!a->valid_nro) {
        snprintf(out_msg, msgn, "Selected file is not a valid NRO0 homebrew binary.");
        return false;
    }
    if (a->has_spaces) {
        snprintf(out_msg, msgn, "Path contains spaces — rename the folder/file (loader cannot open paths with spaces).");
        return false;
    }
    if (fs->donor_count == 0 || fs->donor_sel < 0 || fs->donor_sel >= fs->donor_count) {
        snprintf(out_msg, msgn, "No Switch 2 (04...) donor main.npdm found. Install or launch any Switch 2 game and rescan.");
        return false;
    }
    const OvDonor *dn = &fs->donors[fs->donor_sel];
    if (!dn->sw2) {
        snprintf(out_msg, msgn, "Selected donor is not a Switch 2 (04...) RSA-3072 main.npdm.");
        return false;
    }

    // Parse .nro metadata & embedded 256x256 JPEG icon
    NspNroMeta meta;
    uint8_t *icon = NULL;
    size_t icon_n = 0;
    char perr[200] = "";
    memset(&meta, 0, sizeof(meta));
    nsp_parse_nro_file(a->path, a->sd_path, &meta, &icon, &icon_n, perr, sizeof(perr));

    uint64_t tid = opts->title_id ? opts->title_id : ov_fwd_compute_tid(dn, a->sd_path, 0);
    if (out_tid) *out_tid = tid;
    char tid_hex[20];
    snprintf(tid_hex, sizeof(tid_hex), "%016llX", (unsigned long long)tid);

    mkdir_p_sd(OV_FWD_DIR);
    char stem[200];
    snprintf(stem, sizeof(stem), "%.199s", a->file);
    size_t sl = strlen(stem);
    if (sl > 4) stem[sl - 4] = 0;
    char safe[200];
    size_t sp = 0;
    for (const char *p = stem; *p && sp + 1 < sizeof(safe); p++) {
        unsigned char c = (unsigned char)*p;
        safe[sp++] = ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                      (c >= '0' && c <= '9') || c == '-' || c == '_') ? (char)c : '_';
    }
    safe[sp] = 0;
    if (!safe[0]) snprintf(safe, sizeof(safe), "forwarder");

    char nsp_fs[512];
    snprintf(nsp_fs, sizeof(nsp_fs), "%s/%s_%s.nsp", OV_FWD_DIR, safe, tid_hex);
    if (out_nsp_path && nsp_cap) snprintf(out_nsp_path, nsp_cap, "%s", nsp_fs);

    // Step 1: Build & verify unencrypted Switch 2 forwarder .nsp
    g_fwd_prog.cb = cb;
    g_fwd_prog.ctx = ctx;
    g_fwd_prog.pct_base = 0;
    g_fwd_prog.pct_span = opts->install_to_home ? 35 : 95;

    const char *app_name = meta.name[0] ? meta.name : (a->title[0] ? a->title : stem);
    const char *author = meta.author[0] ? meta.author : "Homebrew";
    const char *version = meta.version[0] ? meta.version : "1.0.0";

    NspBuildConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.loader_bytes = EMBEDDED_LOADER_MAIN;
    cfg.loader_size = EMBEDDED_LOADER_MAIN_size;
    cfg.npdm_path = dn->path;
    cfg.out_path = nsp_fs;
    cfg.name = app_name;
    cfg.author = author;
    cfg.version = version;
    cfg.title_id_hex = tid_hex;
    cfg.icon_bytes = icon;
    cfg.icon_size = icon_n;
    cfg.nro_path = a->sd_path;
    cfg.nro_argv = "";
    cfg.return_to_menu = opts->return_to_menu;
    cfg.no_user_select = opts->no_user_select;
    cfg.verify = true;
    cfg.progress_cb = nsp_prog_bridge;
    cfg.progress_ctx = &g_fwd_prog;

    size_t written = 0;
    char err[320] = "";
    bool ok = nsp_build_to_file(&cfg, &written, err, sizeof(err));
    free(icon);
    if (!ok) {
        snprintf(out_msg, msgn, "%.310s", err[0] ? err : "Failed to build forwarder .nsp.");
        app_log("Forwarder build failed (%s): %s", a->sd_path, out_msg);
        return false;
    }

    // Re-verify the written .nsp from SD
    FILE *g = fopen(nsp_fs, "rb");
    if (!g) {
        snprintf(out_msg, msgn, "Built forwarder .nsp cannot be reopened from SD.");
        return false;
    }
    fseek(g, 0, SEEK_END);
    long sz = ftell(g);
    fseek(g, 0, SEEK_SET);
    uint8_t *buf = (sz > 0 && sz <= (64L << 20)) ? (uint8_t *)malloc((size_t)sz) : NULL;
    bool vok = buf && fread(buf, 1, (size_t)sz, g) == (size_t)sz;
    fclose(g);
    if (vok) vok = nsp_verify_buffer(buf, (size_t)sz, err, sizeof(err));
    free(buf);
    fsdevCommitDevice("sdmc");
    if (!vok) {
        snprintf(out_msg, msgn, "%.310s", err[0] ? err : "Verification of built forwarder .nsp failed.");
        app_log("Forwarder verify failed (%s): %s", nsp_fs, out_msg);
        return false;
    }

    app_log("Forwarder .nsp built & verified: %s (%ld B, TID %s -> %s)", nsp_fs, sz, tid_hex, a->sd_path);

    if (!opts->install_to_home) {
        if (cb) cb(ctx, 100, "Done");
        snprintf(out_msg, msgn, "Built verified Switch 2 forwarder (%s, %s) -> %s",
                 app_name, tid_hex, nsp_fs);
        return true;
    }

    // Step 2: Install verified forwarder .nsp directly to Switch 2 HOME (NAND)
    char live_keys[OV_KEYSCAN_PATH_MAX];
    ov_keyscan_find(live_keys, sizeof(live_keys), SS_ROOT);
    keys_path = live_keys;
    if (!keys_path[0]) {
        snprintf(out_msg, msgn,
                 "Built .nsp at %s, but SD:/switch/prod.keys is missing (required to encrypt NCA headers for HOME).",
                 nsp_fs);
        return false;
    }
    if (!dn->has_codeinfo) {
        snprintf(out_msg, msgn,
                 "Built .nsp at %s, but donor has no codeinfo.bin in %s. Press Y to rescan/harvest a Switch 2 host.",
                 nsp_fs, HOSTS_DIR);
        return false;
    }

    SigSource before_sig = plat_signature_source();
    int put = plat_signature_plugin_install();
    if ((put > 0 && before_sig != SIGSRC_HEN) ||
        before_sig == SIGSRC_NONE || before_sig == SIGSRC_PLUGIN_OUTDATED) {
        if (out_need_restart) *out_need_restart = true;
    }

    const char *vfs_nsp = (strncmp(nsp_fs, "sdmc:", 5) == 0) ? (nsp_fs + 5) : nsp_fs;

    HomeTarget target;
    memset(&target, 0, sizeof(target));
    target.where = HOME_NAND;
    target.files = HOME_FILES_DUMP;
    target.stub_package = false;

    HomeInstall hres;
    memset(&hres, 0, sizeof(hres));

    g_fwd_prog.pct_base = 35;
    g_fwd_prog.pct_span = 63;

    plat_keep_awake(true);
    ok = home_install(vfs_nsp, NULL, keys_path, &target, NULL, 0, ss_fwd_progress, &hres, err, sizeof(err));
    plat_keep_awake(false);

    if (!ok) {
        snprintf(out_msg, msgn, "Built .nsp, but HOME install failed: %.280s", err[0] ? err : "unknown error");
        app_log("Forwarder HOME install failed (%s): %s", vfs_nsp, out_msg);
        return false;
    }

    // Auto-clear FunctionBlackList if not already cleared (read-only no-op on already-cleared consoles)
    char bl_note[96] = "";
    int bl_res = ov_blacklist_auto_clear_on_install(bl_note, sizeof(bl_note));

    if (cb) cb(ctx, 100, "Installed to HOME!");
    snprintf(out_msg, msgn, "Installed '%s' (%016llX) to HOME! Target: sdmc:%s%s%s",
             hres.name[0] ? hres.name : app_name,
             (unsigned long long)(hres.app_id ? hres.app_id : tid),
             a->sd_path,
             (bl_res == 1 && bl_note[0]) ? " " : "",
             (bl_res == 1 && bl_note[0]) ? bl_note : "");
    app_log("Forwarder installed to HOME: %s", out_msg);
    return true;
}

bool ov_fwd_build(OvFwdState *fs, int app_idx, OvFwdProgress cb, void *ctx,
                  char *out_path, size_t out_cap, char *err, size_t errn) {
    if (!fs || app_idx < 0 || app_idx >= fs->count) {
        snprintf(err, errn, "No .nro selected");
        return false;
    }
    OvFwdOptions opts = { .title_id = 0, .no_user_select = true, .return_to_menu = false, .install_to_home = false };
    return ov_fwd_build_and_install(fs, &fs->apps[app_idx], &opts, NULL, cb, ctx,
                                    NULL, NULL, out_path, out_cap, err, errn);
}
