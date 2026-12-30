// OunceVault — offline Per-Game Extras Finder (see include/ov_extras.h).
#include "ov_extras.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static char g_sd_root[OV_EXTRAS_PATH_MAX]   = "sdmc:/";
static char g_user_root[OV_EXTRAS_PATH_MAX] = "user:/project_spider";

void ov_extras_set_roots(const char *sd_root, const char *user_root) {
    if (sd_root && sd_root[0]) snprintf(g_sd_root, sizeof(g_sd_root), "%s", sd_root);
    if (user_root && user_root[0]) snprintf(g_user_root, sizeof(g_user_root), "%s", user_root);
}
const char *ov_extras_sd_root(void) { return g_sd_root; }
const char *ov_extras_user_root(void) { return g_user_root; }

uint64_t ov_extras_base_tid(uint64_t tid) { return tid & ~0xFFFULL; }
uint64_t ov_extras_update_tid(uint64_t tid) { return (tid & ~0xFFFULL) | 0x800ULL; }

// ---------- small helpers ----------
static bool is_hex(char ch) { return isxdigit((unsigned char)ch) != 0; }

static bool ends_with_ci(const char *s, const char *suffix) {
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && strcasecmp(s + a - b, suffix) == 0;
}

static bool contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return false;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        if (strncasecmp(p, needle, nl) == 0) return true;
    }
    return false;
}

static void join_path(char *out, size_t n, const char *dir, const char *name) {
    size_t dl = strlen(dir);
    if (dl > 0 && dir[dl - 1] == '/') snprintf(out, n, "%s%s", dir, name);
    else snprintf(out, n, "%s/%s", dir, name);
}

static bool stat_kind(const char *p, bool *is_dir, uint64_t *size) {
    struct stat sb;
    if (stat(p, &sb) != 0) return false;
    if (is_dir) *is_dir = S_ISDIR(sb.st_mode);
    if (size) *size = S_ISREG(sb.st_mode) ? (uint64_t)sb.st_size : 0;
    return true;
}

static bool hex16_at(const char *p) {
    for (int i = 0; i < 16; i++) if (!is_hex(p[i])) return false;
    return !is_hex(p[16]);
}

// Iterate 16-hex TitleIDs in a string. *pos is the search cursor.
static bool next_tid(const char *s, size_t *pos, uint64_t *out) {
    size_t n = strlen(s);
    for (size_t i = *pos; i + 16 <= n; i++) {
        if (i > 0 && is_hex(s[i - 1])) continue;
        if (!hex16_at(s + i)) continue;
        char buf[17];
        memcpy(buf, s + i, 16);
        buf[16] = 0;
        *out = strtoull(buf, NULL, 16);
        *pos = i + 16;
        return true;
    }
    *pos = n;
    return false;
}

bool ov_extras_extract_tid(const char *name, uint64_t *out_tid) {
    if (!name) return false;
    size_t pos = 0;
    uint64_t t = 0;
    if (!next_tid(name, &pos, &t)) return false;
    if (out_tid) *out_tid = t;
    return true;
}

static bool name_has_tid(const char *name, uint64_t tid) {
    char hex[20];
    snprintf(hex, sizeof(hex), "%016llX", (unsigned long long)tid);
    return contains_ci(name, hex);
}

static bool has_update_marker(const char *name) {
    return contains_ci(name, "[upd]") || contains_ci(name, "update") || contains_ci(name, "[patch]") ||
           contains_ci(name, "patch");
}

static bool has_dlc_marker(const char *name) {
    return contains_ci(name, "dlc") || contains_ci(name, "add-on") || contains_ci(name, "addon");
}

static bool is_dump_ext(const char *name) {
    return ends_with_ci(name, ".nsp") || ends_with_ci(name, ".nsz") || ends_with_ci(name, ".xci") ||
           ends_with_ci(name, ".xcz") || ends_with_ci(name, ".nup");
}

static bool is_nup_ext(const char *name) { return ends_with_ci(name, ".nup"); }

OvExtraClass ov_extras_classify_dump(const char *filename, uint64_t base_tid, uint64_t *out_found_tid) {
    if (out_found_tid) *out_found_tid = 0;
    if (!filename || !filename[0] || filename[0] == '.') return OV_EXTRA_CLASS_NONE;
    if (!is_dump_ext(filename)) return OV_EXTRA_CLASS_NONE;
    base_tid &= ~0xFFFULL;
    if (base_tid == 0) return OV_EXTRA_CLASS_NONE;
    const uint64_t upd = base_tid | 0x800ULL;

    size_t pos = 0;
    uint64_t t = 0;
    bool saw_base = false;
    OvExtraClass res = OV_EXTRA_CLASS_NONE;
    uint64_t res_tid = 0;
    while (next_tid(filename, &pos, &t)) {
        uint64_t tb = t & ~0xFFFULL;
        if (t == upd || tb == upd) {
            res = OV_EXTRA_CLASS_UPDATE;
            res_tid = t;
            break;
        }
        if (tb >= base_tid + 0x1000ULL && tb < base_tid + 0x100000ULL) {
            if (res == OV_EXTRA_CLASS_NONE) { res = OV_EXTRA_CLASS_DLC; res_tid = t; }
            continue;
        }
        if (tb == base_tid) {
            saw_base = true;
            if (res_tid == 0) res_tid = t;
        }
    }
    if (res == OV_EXTRA_CLASS_NONE && (saw_base || name_has_tid(filename, base_tid))) {
        bool upd_m = has_update_marker(filename);
        bool dlc_m = has_dlc_marker(filename);
        if (upd_m && !dlc_m) res = OV_EXTRA_CLASS_UPDATE;
        else if (dlc_m && !upd_m) res = OV_EXTRA_CLASS_DLC;
        else if (upd_m && dlc_m) res = OV_EXTRA_CLASS_UPDATE;
        if (res != OV_EXTRA_CLASS_NONE && res_tid == 0) res_tid = base_tid;
    }
    // DLC packages are .nsp/.nsz/.xci/.xcz (a .nup is never a standalone DLC here).
    if (res == OV_EXTRA_CLASS_DLC && is_nup_ext(filename)) res = OV_EXTRA_CLASS_NONE;
    if (out_found_tid) *out_found_tid = res_tid;
    return res;
}

const char *ov_extras_kind_label(OvExtraKind k) {
    switch (k) {
    case OV_EXTRA_UPDATE: return "UPDATE";
    case OV_EXTRA_DLC:    return "DLC";
    case OV_EXTRA_MOD:    return "MOD";
    case OV_EXTRA_SAVE:   return "SAVE";
    case OV_EXTRA_COVER:  return "COVER";
    default:              return "?";
    }
}

// ---------- result list ----------
static bool result_has_path(const OvExtrasResult *r, const char *path) {
    for (int i = 0; i < r->count; i++) {
        if (strcasecmp(r->items[i].path, path) == 0) return true;
    }
    return false;
}

static OvExtraItem *result_add(OvExtrasResult *r, OvExtraKind kind, const char *path, const char *name,
                               bool is_dir, uint64_t size, uint64_t tid) {
    if (result_has_path(r, path)) return NULL;
    if (r->count >= OV_EXTRAS_MAX_ITEMS) { r->truncated = true; return NULL; }
    OvExtraItem *it = &r->items[r->count++];
    memset(it, 0, sizeof(*it));
    it->kind = kind;
    snprintf(it->path, sizeof(it->path), "%s", path);
    snprintf(it->name, sizeof(it->name), "%s", name);
    it->is_dir = is_dir;
    it->size = size;
    it->tid = tid;
    r->counts[kind]++;
    return it;
}

// Bounded recursive folder size.
static void folder_size(const char *dir, int depth, uint64_t *sum, int *budget, bool *partial) {
    if (depth > 6 || *budget <= 0) { *partial = true; return; }
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        if (--(*budget) <= 0) { *partial = true; break; }
        char full[OV_EXTRAS_PATH_MAX + 260];
        join_path(full, sizeof(full), dir, de->d_name);
        struct stat sb;
        if (stat(full, &sb) != 0) continue;
        if (S_ISDIR(sb.st_mode)) folder_size(full, depth + 1, sum, budget, partial);
        else if (S_ISREG(sb.st_mode)) *sum += (uint64_t)sb.st_size;
    }
    closedir(d);
}

static void fill_folder_size(OvExtraItem *it) {
    if (!it || !it->is_dir) return;
    int budget = 4000;
    bool partial = false;
    uint64_t sum = 0;
    folder_size(it->path, 0, &sum, &budget, &partial);
    it->size = sum;
    it->size_partial = partial;
}

// ---------- package scan (updates / DLC) ----------
static bool package_skip_dir(const char *parent_name, const char *name, int depth) {
    if (!name[0] || name[0] == '.') return true;
    static const char *const skip[] = {
        "Nintendo", "emuMMC", "atmosphere", "kaihen", "JKSV", "bootloader", "config",
        "System Volume Information", "__MACOSX", "covers", "saves", "mods", "nx2-flow",
        "save", "saveMeta", "temp", "Album", "backup", "backups", "Logs",
    };
    (void)parent_name;
    (void)depth;
    for (size_t i = 0; i < sizeof(skip) / sizeof(skip[0]); i++) {
        if (strcasecmp(name, skip[i]) == 0) return true;
    }
    return false;
}

static bool entry_is_dir(const struct dirent *de, const char *full) {
#ifdef DT_DIR
    if (de->d_type == DT_DIR) return true;
    if (de->d_type == DT_REG) return false;
#endif
    bool d = false;
    if (!stat_kind(full, &d, NULL)) return false;
    return d;
}

static void consider_package(OvExtrasResult *r, const char *full, const char *name, bool is_dir) {
    uint64_t found = 0;
    OvExtraClass cl = ov_extras_classify_dump(name, r->base_tid, &found);
    if (cl == OV_EXTRA_CLASS_NONE) return;
    uint64_t size = 0;
    bool d = false;
    if (!stat_kind(full, &d, &size)) return;
    if (is_dir) {
        // Split dump folder (e.g. "Game.nsp/00"): only count it when it holds parts.
        char p00[OV_EXTRAS_PATH_MAX + 300];
        join_path(p00, sizeof(p00), full, "00");
        bool pd = false;
        if (!stat_kind(p00, &pd, NULL) || pd) return;
    } else if (d) {
        return;
    }
    OvExtraItem *it = result_add(r, cl == OV_EXTRA_CLASS_UPDATE ? OV_EXTRA_UPDATE : OV_EXTRA_DLC,
                                 full, name, is_dir, size, found);
    if (it && is_dir) fill_folder_size(it);
    if (it) {
        const char *dot = strrchr(name, '.');
        snprintf(it->note, sizeof(it->note), "%s%s", dot ? dot + 1 : "", is_dir ? " (split)" : "");
        for (char *p = it->note; *p; p++) *p = (char)toupper((unsigned char)*p);
    }
}

static void scan_packages(OvExtrasResult *r, const char *dir, int depth) {
    if (depth > OV_EXTRAS_MAX_DEPTH) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *name = de->d_name;
        if (!name[0] || name[0] == '.') continue;
        char full[OV_EXTRAS_PATH_MAX + 260];
        join_path(full, sizeof(full), dir, name);
        bool is_dir = entry_is_dir(de, full);
        if (is_dir) {
            if (is_dump_ext(name)) {
                consider_package(r, full, name, true);
                continue;
            }
            if (package_skip_dir(NULL, name, depth)) continue;
            scan_packages(r, full, depth + 1);
        } else {
            consider_package(r, full, name, false);
        }
    }
    closedir(d);
}

// ---------- mods ----------
static void mod_note(OvExtraItem *it) {
    if (!it) return;
    if (!it->is_dir) snprintf(it->note, sizeof(it->note), "ZIP archive");
    else snprintf(it->note, sizeof(it->note), "%s", it->disabled ? "Disabled" : "Enabled");
}

// Look for "<root>/<TID>" and "<root>/<TID>.disabled".
static void scan_mod_tid_root(OvExtrasResult *r, const char *root) {
    char hex[20];
    snprintf(hex, sizeof(hex), "%016llX", (unsigned long long)r->base_tid);
    for (int dis = 0; dis < 2; dis++) {
        char full[OV_EXTRAS_PATH_MAX + 64];
        snprintf(full, sizeof(full), "%s/%s%s", root, hex, dis ? ".disabled" : "");
        bool d = false;
        if (!stat_kind(full, &d, NULL) || !d) {
            // Some tools write lowercase hex folder names.
            char low[20];
            snprintf(low, sizeof(low), "%016llx", (unsigned long long)r->base_tid);
            snprintf(full, sizeof(full), "%s/%s%s", root, low, dis ? ".disabled" : "");
            if (!stat_kind(full, &d, NULL) || !d) continue;
        }
        const char *nm = strrchr(full, '/');
        OvExtraItem *it = result_add(r, OV_EXTRA_MOD, full, nm ? nm + 1 : full, true, 0, r->base_tid);
        if (it) {
            it->disabled = dis != 0;
            it->can_toggle = true;
            mod_note(it);
            fill_folder_size(it);
        }
    }
}

static bool mod_name_matches(const OvExtrasResult *r, const char *name) {
    if (name_has_tid(name, r->base_tid)) return true;
    // Also accept the update TID in a mod folder name.
    if (name_has_tid(name, r->base_tid | 0x800ULL)) return true;
    return false;
}

// Generic mods folder: direct children (folders or .zip) whose name carries the TID.
static void scan_mod_generic_root(OvExtrasResult *r, const char *root) {
    DIR *d = opendir(root);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *name = de->d_name;
        if (!name[0] || name[0] == '.') continue;
        if (!mod_name_matches(r, name)) continue;
        char full[OV_EXTRAS_PATH_MAX + 260];
        join_path(full, sizeof(full), root, name);
        bool is_dir = entry_is_dir(de, full);
        bool zip = !is_dir && ends_with_ci(name, ".zip");
        if (!is_dir && !zip) continue;
        uint64_t size = 0;
        stat_kind(full, NULL, &size);
        uint64_t tid = 0;
        ov_extras_extract_tid(name, &tid);
        OvExtraItem *it = result_add(r, OV_EXTRA_MOD, full, name, is_dir, size, tid);
        if (it) {
            size_t nl = strlen(name);
            it->disabled = is_dir && nl > 9 && strcasecmp(name + nl - 9, ".disabled") == 0;
            it->can_toggle = is_dir;
            mod_note(it);
            if (is_dir) fill_folder_size(it);
        }
    }
    closedir(d);
}

// ---------- saves & covers ----------
// Lowercase and drop punctuation/spaces so "South Park: The Fractured But Whole"
// matches a folder named "South Park The Fractured But Whole".
static void normalize_name(const char *in, char *out, size_t n) {
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && o + 1 < n; p++) {
        if (isalnum(*p)) out[o++] = (char)tolower(*p);
        else if (*p >= 0x80) out[o++] = (char)*p; // keep UTF-8 bytes
    }
    out[o] = 0;
}

static bool game_name_matches(const OvExtrasResult *r, const char *name) {
    size_t gl = strlen(r->name);
    if (gl < 4) return false;
    // Ignore placeholder names that are just the TID.
    if (gl == 16 && hex16_at(r->name)) return false;
    if (contains_ci(name, r->name)) return true;
    char gn[160], nn[320];
    normalize_name(r->name, gn, sizeof(gn));
    if (strlen(gn) < 4) return false;
    normalize_name(name, nn, sizeof(nn));
    return strstr(nn, gn) != NULL;
}

static int cmp_extra(const void *a, const void *b) {
    const OvExtraItem *ia = (const OvExtraItem *)a, *ib = (const OvExtraItem *)b;
    if (ia->kind != ib->kind) return (int)ia->kind - (int)ib->kind;
    return strcasecmp(ia->name, ib->name);
}

static bool save_name_matches(const OvExtrasResult *r, const char *name) {
    if (name_has_tid(name, r->base_tid)) return true;
    uint64_t t = 0;
    size_t pos = 0;
    while (next_tid(name, &pos, &t)) {
        uint64_t tb = t & ~0xFFFULL;
        if (tb == r->base_tid || tb == (r->base_tid | 0x800ULL)) return true;
    }
    return game_name_matches(r, name);
}

static void scan_saves_root(OvExtrasResult *r, const char *root, int depth) {
    if (depth > 3) return;
    DIR *d = opendir(root);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *name = de->d_name;
        if (!name[0] || name[0] == '.') continue;
        char full[OV_EXTRAS_PATH_MAX + 260];
        join_path(full, sizeof(full), root, name);
        bool is_dir = entry_is_dir(de, full);
        if (save_name_matches(r, name)) {
            uint64_t size = 0;
            stat_kind(full, NULL, &size);
            uint64_t tid = 0;
            ov_extras_extract_tid(name, &tid);
            OvExtraItem *it = result_add(r, OV_EXTRA_SAVE, full, name, is_dir, size, tid);
            if (it) {
                snprintf(it->note, sizeof(it->note), "%s", is_dir ? "Backup folder" : "Backup file");
                if (is_dir) fill_folder_size(it);
            }
            continue; // don't descend into a matched backup (its dated subfolders belong to it)
        }
        // JKSV / Checkpoint layout: <root>/<Game Name or TID>/<backup>. Descend a little.
        if (is_dir && depth < 2) scan_saves_root(r, full, depth + 1);
    }
    closedir(d);
}

static bool is_image_ext(const char *name) {
    return ends_with_ci(name, ".jpg") || ends_with_ci(name, ".jpeg") || ends_with_ci(name, ".png");
}

static void scan_covers_root(OvExtrasResult *r, const char *root) {
    DIR *d = opendir(root);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *name = de->d_name;
        if (!name[0] || name[0] == '.') continue;
        if (!is_image_ext(name)) continue;
        if (!save_name_matches(r, name)) continue;
        char full[OV_EXTRAS_PATH_MAX + 260];
        join_path(full, sizeof(full), root, name);
        bool is_dir = false;
        uint64_t size = 0;
        if (!stat_kind(full, &is_dir, &size) || is_dir) continue;
        uint64_t tid = 0;
        ov_extras_extract_tid(name, &tid);
        OvExtraItem *it = result_add(r, OV_EXTRA_COVER, full, name, false, size, tid);
        if (it) snprintf(it->note, sizeof(it->note), "Image");
    }
    closedir(d);
}

static void sd_sub(char *out, size_t n, const char *sub) {
    join_path(out, n, g_sd_root, sub);
}
static void user_sub(char *out, size_t n, const char *sub) {
    join_path(out, n, g_user_root, sub);
}

void ov_extras_scan(OvExtrasResult *r, uint64_t tid, const char *game_name, bool user_mounted) {
    if (!r) return;
    memset(r, 0, sizeof(*r));
    r->tid = tid;
    r->base_tid = tid & ~0xFFFULL;
    snprintf(r->name, sizeof(r->name), "%s", game_name ? game_name : "");
    char p[OV_EXTRAS_PATH_MAX];

    // 1 + 2: updates and DLC packages on SD and NAND user:/project_spider.
    scan_packages(r, g_sd_root, 0);
    if (user_mounted) scan_packages(r, g_user_root, 0);

    // 3: installed mods (enabled and .disabled siblings).
    sd_sub(p, sizeof(p), "atmosphere/contents");      scan_mod_tid_root(r, p);
    sd_sub(p, sizeof(p), "kaihen/contents");          scan_mod_tid_root(r, p);
    sd_sub(p, sizeof(p), "switch/nx2-flow/mods");     scan_mod_tid_root(r, p);
    sd_sub(p, sizeof(p), "mods");                     scan_mod_generic_root(r, p);
    sd_sub(p, sizeof(p), "switch/mods");              scan_mod_generic_root(r, p);
    sd_sub(p, sizeof(p), "switch/ouncevault/mods");   scan_mod_generic_root(r, p);

    // 4: save backups.
    sd_sub(p, sizeof(p), "switch/ouncevault/saves");  scan_saves_root(r, p, 0);
    sd_sub(p, sizeof(p), "JKSV");                     scan_saves_root(r, p, 0);
    sd_sub(p, sizeof(p), "switch/Checkpoint/saves");  scan_saves_root(r, p, 0);
    if (user_mounted) { user_sub(p, sizeof(p), "saves"); scan_saves_root(r, p, 0); }

    // 5: custom covers.
    sd_sub(p, sizeof(p), "switch/ouncevault/covers"); scan_covers_root(r, p);
    sd_sub(p, sizeof(p), "covers");                   scan_covers_root(r, p);
    if (user_mounted) { user_sub(p, sizeof(p), "covers"); scan_covers_root(r, p); }

    if (r->count > 1) qsort(r->items, (size_t)r->count, sizeof(r->items[0]), cmp_extra);
    r->scanned = true;
}

bool ov_extras_toggle_mod(OvExtraItem *it, char *msg, size_t msgn) {
    if (msg && msgn) msg[0] = 0;
    if (!it || it->kind != OV_EXTRA_MOD || !it->can_toggle || !it->is_dir) {
        if (msg) snprintf(msg, msgn, "Only installed mod folders can be enabled or disabled.");
        return false;
    }
    char other[OV_EXTRAS_PATH_MAX + 16];
    size_t pl = strlen(it->path);
    if (pl + 9 >= OV_EXTRAS_PATH_MAX) {
        if (msg) snprintf(msg, msgn, "Toggle failed: path too long.");
        return false;
    }
    bool was_disabled = pl > 9 && strcasecmp(it->path + pl - 9, ".disabled") == 0;
    if (was_disabled) {
        snprintf(other, sizeof(other), "%.*s", (int)(pl - 9), it->path);
    } else {
        snprintf(other, sizeof(other), "%s.disabled", it->path);
    }
    bool d = false;
    if (stat_kind(other, &d, NULL)) {
        if (msg) snprintf(msg, msgn, "Cannot toggle: %s already exists.", strrchr(other, '/') ? strrchr(other, '/') + 1 : other);
        return false;
    }
    if (rename(it->path, other) != 0) {
        if (msg) snprintf(msg, msgn, "Toggle failed (rename error %d).", errno);
        return false;
    }
    memcpy(it->path, other, strlen(other) + 1);
    const char *nm = strrchr(it->path, '/');
    snprintf(it->name, sizeof(it->name), "%.159s", nm ? nm + 1 : it->path);
    it->disabled = !was_disabled;
    mod_note(it);
    if (msg) snprintf(msg, msgn, "Mod %s: %s", it->disabled ? "disabled" : "enabled", it->name);
    return true;
}
