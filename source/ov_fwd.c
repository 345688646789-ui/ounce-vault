#include "ov_fwd.h"
#include "nsp_core.h"
#include "embedded_loader.h"
#include <switch.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static bool ends_ci(const char *n, const char *ext) {
    size_t l = strlen(n), e = strlen(ext);
    return l > e && strcasecmp(n + l - e, ext) == 0;
}

static int app_cmp(const void *a, const void *b) {
    return strcasecmp(((const OvFwdApp *)a)->sd_path, ((const OvFwdApp *)b)->sd_path);
}

static void fill_meta(OvFwdApp *a) {
    NspNroMeta m;
    char err[200];
    uint8_t *icon = NULL;
    size_t icon_n = 0;
    memset(&m, 0, sizeof(m));
    bool ok = nsp_parse_nro_file(a->path, a->sd_path, &m, &icon, &icon_n, err, sizeof(err));
    free(icon);
    a->valid_nro = ok;
    a->has_icon = ok && m.has_icon;
    if (ok) {
        snprintf(a->title, sizeof(a->title), "%s", m.name);
        snprintf(a->author, sizeof(a->author), "%s", m.author);
        snprintf(a->version, sizeof(a->version), "%s", m.version);
    } else {
        snprintf(a->title, sizeof(a->title), "%s", a->file);
        a->author[0] = 0; a->version[0] = 0;
    }
}

static void add_app(OvFwdState *fs, const char *dir, const char *sd_dir, const char *name) {
    if (fs->count >= OV_MAX_FWD_APPS) return;
    OvFwdApp *a = &fs->apps[fs->count];
    memset(a, 0, sizeof(*a));
    snprintf(a->path, sizeof(a->path), "%s/%s", dir, name);
    snprintf(a->sd_path, sizeof(a->sd_path), "%s/%s", sd_dir, name);
    snprintf(a->file, sizeof(a->file), "%s", name);
    struct stat sb;
    if (stat(a->path, &sb) != 0 || !S_ISREG(sb.st_mode)) return;
    a->size = (uint64_t)sb.st_size;
    a->has_spaces = strchr(a->sd_path, ' ') != NULL;
    fill_meta(a);
    fs->count++;
}

static void scan_switch(OvFwdState *fs, const char *dir, const char *sd_dir, int depth) {
    if (depth > 4) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char full[512], sdp[512];
        snprintf(full, sizeof(full), "%s/%s", dir, e->d_name);
        snprintf(sdp, sizeof(sdp), "%s/%s", sd_dir, e->d_name);
        struct stat sb;
        if (stat(full, &sb) != 0) continue;
        if (S_ISDIR(sb.st_mode)) scan_switch(fs, full, sdp, depth + 1);
        else if (ends_ci(e->d_name, ".nro")) add_app(fs, dir, sd_dir, e->d_name);
    }
    closedir(d);
}

static bool read_donor(const char *path, NspNpdmInfo *info) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    static uint8_t buf[NSP_MAX_NPDM_SIZE];
    size_t n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    if (n < 0x80) return false;
    return nsp_inspect_npdm(buf, n, info, NULL, 0);
}

static void add_donor(OvFwdState *fs, const char *path, const char *label) {
    if (fs->donor_count >= OV_MAX_DONORS) return;
    for (int i = 0; i < fs->donor_count; i++) if (strcmp(fs->donors[i].path, path) == 0) return;
    NspNpdmInfo info;
    memset(&info, 0, sizeof(info));
    if (!read_donor(path, &info)) return;
    OvDonor *d = &fs->donors[fs->donor_count++];
    memset(d, 0, sizeof(*d));
    snprintf(d->path, sizeof(d->path), "%s", path);
    snprintf(d->label, sizeof(d->label), "%s", label);
    d->host_pid = info.host_pid;
    d->sw2 = (info.host_pid >> 56) == 0x04;
}

static void scan_hosts(OvFwdState *fs, const char *hosts_dir) {
    DIR *d = opendir(hosts_dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char p[512], lbl[96];
        snprintf(p, sizeof(p), "%s/%s/main.npdm", hosts_dir, e->d_name);
        snprintf(lbl, sizeof(lbl), "seedswap host %.80s", e->d_name);
        add_donor(fs, p, lbl);
    }
    closedir(d);
}

void ov_fwd_scan(OvFwdState *fs) {
    memset(fs, 0, sizeof(*fs));
    {
        struct stat hb;
        if (stat("sdmc:/hbmenu.nro", &hb) == 0 && S_ISREG(hb.st_mode) && fs->count < OV_MAX_FWD_APPS) {
            OvFwdApp *a = &fs->apps[fs->count];
            memset(a, 0, sizeof(*a));
            snprintf(a->path, sizeof(a->path), "sdmc:/hbmenu.nro");
            snprintf(a->sd_path, sizeof(a->sd_path), "/hbmenu.nro");
            snprintf(a->file, sizeof(a->file), "hbmenu.nro");
            a->size = (uint64_t)hb.st_size;
            fill_meta(a);
            fs->count++;
        }
    }
    scan_switch(fs, "sdmc:/switch", "/switch", 0);
    if (fs->count > 1) qsort(fs->apps, (size_t)fs->count, sizeof(OvFwdApp), app_cmp);

    add_donor(fs, "sdmc:/switch/ouncevault/main.npdm", "switch/ouncevault/main.npdm");
    scan_hosts(fs, "sdmc:/switch/seedswap/hosts");
    scan_hosts(fs, "sdmc:/seedswap/hosts");
    add_donor(fs, "sdmc:/switch/sw2-nro-forwarder/main.npdm", "sw2-nro-forwarder/main.npdm");
    // Prefer a Switch 2 (04...) donor.
    fs->donor_sel = 0;
    for (int i = 0; i < fs->donor_count; i++) if (fs->donors[i].sw2) { fs->donor_sel = i; break; }

    DIR *d = opendir(OV_FWD_DIR);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) if (ends_ci(e->d_name, ".nsp")) fs->built_count++;
        closedir(d);
    }
}

static uint64_t fnv1a(const char *s, uint64_t h) {
    while (*s) { h ^= (unsigned char)*s++; h *= 1099511628211ULL; }
    return h;
}

static void mkdir_p_sd(const char *path) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + strlen("sdmc:/"); *p; p++) {
        if (*p == '/') { *p = 0; mkdir(tmp, 0777); *p = '/'; }
    }
    mkdir(tmp, 0777);
}

bool ov_fwd_build(OvFwdState *fs, int app_idx, OvFwdProgress cb, void *ctx,
                  char *out_path, size_t out_cap, char *err, size_t errn) {
    err[0] = 0;
    if (app_idx < 0 || app_idx >= fs->count) { snprintf(err, errn, "No .nro selected"); return false; }
    const OvFwdApp *a = &fs->apps[app_idx];
    if (!a->valid_nro) { snprintf(err, errn, "Selected file is not a valid NRO0"); return false; }
    if (a->has_spaces) { snprintf(err, errn, "Path contains spaces - rename it (loader cannot open it)"); return false; }
    if (fs->donor_count == 0 || fs->donor_sel < 0 || fs->donor_sel >= fs->donor_count) {
        snprintf(err, errn, "No donor main.npdm found");
        return false;
    }
    const OvDonor *dn = &fs->donors[fs->donor_sel];
    if (!dn->sw2) { snprintf(err, errn, "Donor is not a Switch 2 (04...) main.npdm"); return false; }

    // Donor npdm
    FILE *f = fopen(dn->path, "rb");
    if (!f) { snprintf(err, errn, "Cannot open donor %s", dn->path); return false; }
    static uint8_t npdm[NSP_MAX_NPDM_SIZE];
    size_t npdm_n = fread(npdm, 1, sizeof(npdm), f);
    fclose(f);
    NspNpdmInfo info;
    memset(&info, 0, sizeof(info));
    if (!nsp_inspect_npdm(npdm, npdm_n, &info, err, errn)) return false;

    // Icon from the .nro itself (fallback icon is generated by nsp_core)
    NspNroMeta meta;
    uint8_t *icon = NULL; size_t icon_n = 0;
    char perr[200];
    memset(&meta, 0, sizeof(meta));
    nsp_parse_nro_file(a->path, a->sd_path, &meta, &icon, &icon_n, perr, sizeof(perr));

    // Deterministic Title ID from the SD path, inside the donor ACID range.
    uint64_t h = fnv1a(a->sd_path, 1469598103934665603ULL);
    uint64_t lo = info.pid_min, hi = info.pid_max;
    if (lo > hi || hi < NSP_SW2_PID_MIN || lo > NSP_SW2_PID_MAX) { lo = NSP_SW2_PREF_MIN; hi = NSP_SW2_PREF_MAX; }
    else {
        // Prefer the 0400F... homebrew range when the donor allows it.
        uint64_t plo = lo > NSP_SW2_PREF_MIN ? lo : NSP_SW2_PREF_MIN;
        uint64_t phi = hi < NSP_SW2_PREF_MAX ? hi : NSP_SW2_PREF_MAX;
        if (plo <= phi) { lo = plo; hi = phi; }
    }
    lo = (lo + 0xFFFULL) & ~0xFFFULL;
    hi &= ~0xFFFULL;
    if (lo > hi) { lo = hi; }
    uint64_t span = ((hi - lo) >> 12) + 1;
    uint64_t tid = lo + ((h % span) << 12);
    char tid_hex[20];
    snprintf(tid_hex, sizeof(tid_hex), "%016llX", (unsigned long long)tid);

    mkdir_p_sd(OV_FWD_DIR);
    char stem[200];
    snprintf(stem, sizeof(stem), "%s", a->file);
    size_t sl = strlen(stem);
    if (sl > 4) stem[sl - 4] = 0;
    char safe[200]; size_t sp = 0;
    for (const char *p = stem; *p && sp + 1 < sizeof(safe); p++) {
        unsigned char c = (unsigned char)*p;
        safe[sp++] = ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_') ? (char)c : '_';
    }
    safe[sp] = 0;
    if (!safe[0]) snprintf(safe, sizeof(safe), "forwarder");
    snprintf(out_path, out_cap, "%s/%s_%s.nsp", OV_FWD_DIR, safe, tid_hex);

    const char *author = meta.author[0] ? meta.author : "Homebrew";
    NspBuildConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.loader_bytes = EMBEDDED_LOADER_MAIN;
    cfg.loader_size = EMBEDDED_LOADER_MAIN_size;
    cfg.npdm_path = dn->path;
    cfg.out_path = out_path;
    cfg.name = meta.name[0] ? meta.name : stem;
    cfg.author = author;
    cfg.version = meta.version[0] ? meta.version : "1.0.0";
    cfg.title_id_hex = tid_hex;
    cfg.icon_bytes = icon;
    cfg.icon_size = icon_n;
    cfg.nro_path = a->sd_path;
    cfg.nro_argv = "";
    cfg.return_to_menu = false;
    cfg.no_user_select = false;
    cfg.verify = true;
    cfg.progress_cb = cb;
    cfg.progress_ctx = ctx;

    size_t written = 0;
    bool ok = nsp_build_to_file(&cfg, &written, err, errn);
    free(icon);
    if (ok) {
        // Re-verify the written file from SD.
        FILE *g = fopen(out_path, "rb");
        if (!g) { snprintf(err, errn, "Built file cannot be reopened"); return false; }
        fseek(g, 0, SEEK_END);
        long sz = ftell(g);
        fseek(g, 0, SEEK_SET);
        uint8_t *buf = sz > 0 ? (uint8_t *)malloc((size_t)sz) : NULL;
        bool vok = buf && fread(buf, 1, (size_t)sz, g) == (size_t)sz;
        fclose(g);
        if (vok) vok = nsp_verify_buffer(buf, (size_t)sz, err, errn);
        free(buf);
        fsdevCommitDevice("sdmc");
        if (!vok) { if (!err[0]) snprintf(err, errn, "Verification of written .nsp failed"); return false; }
    }
    return ok;
}
