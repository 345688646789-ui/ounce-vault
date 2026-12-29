// OunceVault — portable dump discovery helpers (NAND user:/project_spider + SD card sdmc:/).
// Pure path/name rules + a stdio (opendir) directory walker, shared by the Switch build and host tests.
#include "ov_nup.h"
#include "ov_types.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define OV_SCAN_MAX_DEPTH 8   // folders below the scan root (SD and root USER NAND)

static bool ends_with_ci(const char *s, const char *suffix) {
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && strcasecmp(s + a - b, suffix) == 0;
}

bool ov_nup_is_appledouble(const char *name) {
    return name && name[0] == '.' && name[1] == '_';
}

bool ov_dump_name_is_dump(const char *name) {
    if (!name || !name[0]) return false;
    if (name[0] == '.') return false;            // hidden + macOS AppleDouble "._Game.nup"
    return ends_with_ci(name, ".nup") || ends_with_ci(name, ".nsp") || ends_with_ci(name, ".nsz") ||
           ends_with_ci(name, ".xci") || ends_with_ci(name, ".xcz");
}

bool ov_dump_split_base(const char *name, char *base_out, size_t outn) {
    // Detect foo.{nup,nsp,nsz,xci,xcz}.00 / .001 / .part1
    static const char *const exts[] = { ".nup.", ".nsp.", ".nsz.", ".xci.", ".xcz." };
    if (!name || name[0] == '.') return false;
    for (const char *p = name; *p; p++) {
        if (*p != '.') continue;
        for (int e = 0; e < 5; e++) {
            if (strncasecmp(p, exts[e], 5) != 0) continue;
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
    }
    return false;
}

bool ov_sd_scan_skip_dir(const char *name, int parent_depth) {
    if (!name || !name[0]) return true;
    if (name[0] == '.') return true;   // .Spotlight-V100, .Trashes, .fseventsd, ._*, ...
    static const char *const skip[] = {
        "Nintendo", "kaihen", "System Volume Information", "JKSV", "config",
        "nx2-flow", "atmosphere", "emuMMC", "bootloader", "backup", "backups",
        "__MACOSX",
    };
    (void)parent_depth;
    for (size_t i = 0; i < sizeof(skip) / sizeof(skip[0]); i++) {
        if (strcasecmp(name, skip[i]) == 0) return true;
    }
    // sdmc:/switch is scanned like any other folder (dumps under sdmc:/switch/ouncevault etc.).
    return false;
}

// Root USER NAND: skip system / non-dump directories only.
bool ov_nand_scan_skip_dir(const char *name) {
    if (!name || !name[0]) return true;
    if (name[0] == '.') return true;
    static const char *const skip[] = {
        "Contents", "save", "saveMeta", "temp", "Album", "System Volume Information", "__MACOSX",
    };
    for (size_t i = 0; i < sizeof(skip) / sizeof(skip[0]); i++) {
        if (strcasecmp(name, skip[i]) == 0) return true;
    }
    return false;
}

void ov_nup_to_vfs_path(const char *in, char *out, size_t n) {
    if (!out || n == 0) return;
    out[0] = 0;
    if (!in) return;
    if (strncasecmp(in, "sdmc:", 5) == 0) {
        const char *p = in + 5;
        if (*p == '/') snprintf(out, n, "%s", p);
        else snprintf(out, n, "/%s", p);
        return;
    }
    snprintf(out, n, "%s", in);
}

bool ov_nup_path_is_sd(const char *path) {
    if (!path || !path[0]) return false;
    if (strncasecmp(path, "sdmc:", 5) == 0) return true;
    if (strncmp(path, "user:/", 6) == 0) return false;
    return path[0] == '/';
}

void ov_nup_display_path(const char *path, char *out, size_t n) {
    if (!out || n == 0) return;
    if (!path) { out[0] = 0; return; }
    if (path[0] == '/' && strncasecmp(path, "sdmc:", 5) != 0) snprintf(out, n, "sdmc:%s", path);
    else snprintf(out, n, "%s", path);
}

static bool found_has(const OvDumpFound *out, int count, const char *path) {
    for (int i = 0; i < count; i++) {
        if (strcasecmp(out[i].path, path) == 0) return true;
    }
    return false;
}

static void add_found(OvDumpFound *out, int cap, int *count, const char *path, const char *rel,
                      const char *filename, bool on_sd, bool is_split) {
    if (*count >= cap || found_has(out, *count, path)) return;
    OvDumpFound *f = &out[(*count)++];
    memset(f, 0, sizeof(*f));
    snprintf(f->path, sizeof(f->path), "%s", path);
    snprintf(f->rel_path, sizeof(f->rel_path), "%s", rel);
    snprintf(f->filename, sizeof(f->filename), "%s", filename);
    f->on_sd = on_sd;
    f->is_split = is_split;
}

static void join2(char *out, size_t n, const char *dir, const char *name) {
    size_t dl = strlen(dir);
    if (dl > 0 && dir[dl - 1] == '/') snprintf(out, n, "%s%s", dir, name);
    else snprintf(out, n, "%s/%s", dir, name);
}

static bool is_dir_path(const char *p) {
    struct stat sb;
    return stat(p, &sb) == 0 && S_ISDIR(sb.st_mode);
}

static bool is_file_path(const char *p) {
    struct stat sb;
    return stat(p, &sb) == 0 && S_ISREG(sb.st_mode);
}

// Walk one tree. depth = depth of `dir` below the scan root.
static void walk(OvDumpFound *out, int cap, int *count, const char *dir, const char *rel,
                 int depth, int max_depth, bool on_sd, bool nand_root) {
    if (depth > max_depth || *count >= cap) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && *count < cap) {
        const char *name = de->d_name;
        if (!name[0] || name[0] == '.') continue;          // '.', '..', hidden, AppleDouble
        if (ov_nup_is_appledouble(name)) continue;

        char full[512], r[256];
        join2(full, sizeof(full), dir, name);
        if (rel && rel[0]) snprintf(r, sizeof(r), "%.200s/%.50s", rel, name);
        else snprintf(r, sizeof(r), "%s", name);

        bool dir_entry;
#ifdef DT_DIR
        if (de->d_type == DT_DIR) dir_entry = true;
        else if (de->d_type == DT_REG) dir_entry = false;
        else dir_entry = is_dir_path(full);
#else
        dir_entry = is_dir_path(full);
#endif
        if (dir_entry) {
            if (ov_dump_name_is_dump(name)) {
                char p00[540];
                snprintf(p00, sizeof(p00), "%s/00", full);
                if (is_file_path(p00)) {
                    add_found(out, cap, count, full, r, name, on_sd, true);
                    continue;
                }
            }
            if (on_sd && ov_sd_scan_skip_dir(name, depth)) continue;
            if (nand_root && ov_nand_scan_skip_dir(name)) continue;
            walk(out, cap, count, full, r, depth + 1, max_depth, on_sd, nand_root);
        } else {
            if (ov_dump_name_is_dump(name)) {
                add_found(out, cap, count, full, r, name, on_sd, false);
            } else {
                char base[160];
                if (ov_dump_split_base(name, base, sizeof(base))) {
                    char bf[512], br[256];
                    join2(bf, sizeof(bf), dir, base);
                    if (rel && rel[0]) snprintf(br, sizeof(br), "%s/%s", rel, base);
                    else snprintf(br, sizeof(br), "%s", base);
                    add_found(out, cap, count, bf, br, base, on_sd, true);
                }
            }
        }
    }
    closedir(d);
}

int ov_dumpscan_nand(const char *root, OvDumpFound *out, int cap, int count) {
    if (!root || !out || count >= cap) return count;
    // root USER NAND (user:/): every folder down to depth 8, skipping Contents/, save/, saveMeta/,
    // temp/, Album/ and hidden entries. Results are de-duplicated by path (case-insensitive).
    (void)root;
    walk(out, cap, &count, root, "", 0, OV_SCAN_MAX_DEPTH, false, true);
    return count;
}

int ov_dumpscan_sd(const char *sd_root, OvDumpFound *out, int cap, int count) {
    if (!sd_root || !out || count >= cap) return count;
    // Whole SD card down to depth 8, skipping system/CFW/junk folders (see ov_sd_scan_skip_dir).
    walk(out, cap, &count, sd_root, "", 0, OV_SCAN_MAX_DEPTH, true, false);
    return count;
}
