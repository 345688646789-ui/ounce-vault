#include "ov_move.h"
#include "ov_safety.h"
#include "ov_protect.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#define MOVE_BUF_SIZE (1024 * 1024)

#ifdef OV_MOVE_HOST
const char *ov_move_host_root = ".";
#endif

// Map a logical Switch path to the path used for file operations.
static void real_path(const char *logical, char *out, size_t n) {
#ifdef OV_MOVE_HOST
    const char *colon = strchr(logical, ':');
    if (colon && colon[1] == '/') {
        snprintf(out, n, "%s/%.*s%s", ov_move_host_root, (int)(colon - logical), logical, colon + 1);
        return;
    }
#endif
    snprintf(out, n, "%s", logical);
}

static int rstat(const char *logical, struct stat *sb) {
    char rp[OV_MAX_PATH + 64];
    real_path(logical, rp, sizeof(rp));
    return stat(rp, sb);
}

const char *ov_files_root_for_tab(StorageTab tab) {
    if (tab == TAB_SD) return "sdmc:/";
    if (tab == TAB_USER_ROOT) return "user:/";
    return OV_SAFE_ZONE_ROOT;
}

int ov_move_device(const char *path) {
    if (!path || ov_path_has_traversal(path)) return -1;
    if (strncmp(path, "sdmc:/", 6) == 0) return 0;
    if (strncmp(path, "user:/", 6) == 0) return 1;
    return -1;
}

static void norm_copy(const char *in, char *out, size_t n) {
    ov_normalize_path(in, out, n);
}

// Parent folder of a normalized path ("sdmc:/a/b" -> "sdmc:/a", "sdmc:/a" -> "sdmc:/").
static bool parent_of(const char *path, char *out, size_t n) {
    char tmp[OV_MAX_PATH];
    snprintf(tmp, sizeof(tmp), "%s", path);
    char *slash = strrchr(tmp, '/');
    if (!slash) return false;
    if (slash > tmp && *(slash - 1) == ':') slash[1] = '\0';
    else *slash = '\0';
    if (strlen(tmp) >= n) return false;
    snprintf(out, n, "%s", tmp);
    return true;
}

static const char *base_of(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

bool ov_move_build_dest(const char *src, const char *dest_dir, char *dst, size_t dst_sz) {
    if (!src || !dest_dir || !dst || dst_sz == 0) return false;
    char s[OV_MAX_PATH], d[OV_MAX_PATH];
    norm_copy(src, s, sizeof(s));
    norm_copy(dest_dir, d, sizeof(d));
    const char *base = base_of(s);
    if (base[0] == '\0' || strcmp(base, ".") == 0 || strcmp(base, "..") == 0) return false;
    size_t dl = strlen(d);
    int n;
    if (dl > 0 && d[dl - 1] == '/') n = snprintf(dst, dst_sz, "%s%s", d, base);
    else n = snprintf(dst, dst_sz, "%s/%s", d, base);
    return n > 0 && (size_t)n < dst_sz;
}

bool ov_move_is_into_self(const char *src, bool src_is_dir, const char *dest_dir) {
    if (!src_is_dir) return false;
    char s[OV_MAX_PATH], d[OV_MAX_PATH];
    norm_copy(src, s, sizeof(s));
    norm_copy(dest_dir, d, sizeof(d));
    size_t sl = strlen(s);
    if (strcasecmp(s, d) == 0) return true;
    if (strlen(d) > sl && strncasecmp(d, s, sl) == 0 && d[sl] == '/') return true;
    return false;
}

bool ov_move_is_same_parent(const char *src, const char *dest_dir) {
    char s[OV_MAX_PATH], d[OV_MAX_PATH], p[OV_MAX_PATH];
    norm_copy(src, s, sizeof(s));
    norm_copy(dest_dir, d, sizeof(d));
    if (!parent_of(s, p, sizeof(p))) return false;
    return strcasecmp(p, d) == 0;
}

// Case-insensitive check whether dest_dir already contains an entry named like base.
static bool dest_name_taken(const char *dst) {
    struct stat sb;
    if (rstat(dst, &sb) == 0) return true;
    char parent[OV_MAX_PATH];
    if (!parent_of(dst, parent, sizeof(parent))) return false;
    char rp[OV_MAX_PATH + 64];
    real_path(parent, rp, sizeof(rp));
    DIR *dir = opendir(rp);
    if (!dir) return false;
    const char *base = base_of(dst);
    bool taken = false;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (strcasecmp(ent->d_name, base) == 0) { taken = true; break; }
    }
    closedir(dir);
    return taken;
}

static bool under_ci(const char *path, const char *prefix) {
    size_t pl = strlen(prefix);
    return strncasecmp(path, prefix, pl) == 0;
}

// user:/Contents, user:/save (and anything inside them) are system data: never move them.
static bool is_system_user_path(const char *norm) {
    return strcasecmp(norm, "user:/Contents") == 0 || under_ci(norm, "user:/Contents/") ||
           strcasecmp(norm, "user:/save") == 0 || under_ci(norm, "user:/save/") ||
           strcasecmp(norm, "user:/saveMeta") == 0 || under_ci(norm, "user:/saveMeta/");
}

OvMoveResult ov_move_check(const char *src, const char *dest_dir, bool root_user_unlocked,
                           char *dst_out, size_t dst_sz) {
    if (!src || !dest_dir) return OV_MOVE_BAD_PATH;
    int sd = ov_move_device(src), dd = ov_move_device(dest_dir);
    if (sd < 0 || dd < 0) return OV_MOVE_BAD_PATH;

    char s[OV_MAX_PATH], d[OV_MAX_PATH];
    norm_copy(src, s, sizeof(s));
    norm_copy(dest_dir, d, sizeof(d));
    if (ov_path_is_delete_protected(src, NULL, 0)) return OV_MOVE_PROTECTED;
    if (strcmp(s, "sdmc:/") == 0 || strcmp(s, "user:/") == 0) return OV_MOVE_BAD_PATH;
    const char *base = base_of(s);
    if (base[0] == '\0') return OV_MOVE_BAD_PATH;

    struct stat sb;
    if (rstat(s, &sb) != 0) return OV_MOVE_NOT_FOUND;
    bool is_dir = S_ISDIR(sb.st_mode);

    struct stat db;
    if (rstat(d, &db) != 0 || !S_ISDIR(db.st_mode)) return OV_MOVE_NOT_FOUND;

    // Source permissions: SD anywhere; user:/project_spider children; elsewhere on user:/ only
    // after the Root USER NAND warning was accepted. Never the safe-zone folder itself.
    if (sd == 1) {
        if (strcasecmp(s, OV_SAFE_ZONE_ROOT) == 0) return OV_MOVE_PROTECTED;
        if (is_system_user_path(s)) return OV_MOVE_PROTECTED;
        if (!ov_is_user_safe_zone_child(s) && !root_user_unlocked) return OV_MOVE_PROTECTED;
    }

    // Destination permissions mirror the source rules.
    if (dd == 1) {
        if (is_system_user_path(d)) return OV_MOVE_PROTECTED;
        if (!ov_is_user_safe_zone_dir(d) && !root_user_unlocked) return OV_MOVE_PROTECTED;
    }

    if (ov_move_is_into_self(s, is_dir, d)) return OV_MOVE_INTO_SELF;
    if (ov_move_is_same_parent(s, d)) return OV_MOVE_SAME_PARENT;

    char dst[OV_MAX_PATH];
    if (!ov_move_build_dest(s, d, dst, sizeof(dst))) return OV_MOVE_BAD_PATH;
    if (dst_out && dst_sz) snprintf(dst_out, dst_sz, "%s", dst);
    if (dest_name_taken(dst)) return OV_MOVE_EXISTS;
    return OV_MOVE_OK;
}

// ---------------- tree helpers ----------------

static void count_tree(const char *logical, uint64_t *bytes, uint32_t *files) {
    struct stat sb;
    if (rstat(logical, &sb) != 0) return;
    if (S_ISDIR(sb.st_mode)) {
        char rp[OV_MAX_PATH + 64];
        real_path(logical, rp, sizeof(rp));
        DIR *dir = opendir(rp);
        if (!dir) return;
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
            char sub[OV_MAX_PATH];
            ov_join_path(logical, ent->d_name, sub, sizeof(sub));
            if (strlen(sub) >= OV_MAX_PATH - 1) continue;
            count_tree(sub, bytes, files);
        }
        closedir(dir);
    } else {
        *bytes += (uint64_t)sb.st_size;
        (*files)++;
    }
}

static bool remove_tree(const char *logical) {
    if (ov_path_is_delete_protected(logical, NULL, 0)) return false;
    struct stat sb;
    char rp[OV_MAX_PATH + 64];
    real_path(logical, rp, sizeof(rp));
    if (lstat(rp, &sb) != 0) return errno == ENOENT;
    if (S_ISDIR(sb.st_mode)) {
        DIR *dir = opendir(rp);
        if (!dir) return false;
        bool ok = true;
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
            char sub[OV_MAX_PATH];
            ov_join_path(logical, ent->d_name, sub, sizeof(sub));
            if (strlen(sub) >= OV_MAX_PATH - 1 || !remove_tree(sub)) { ok = false; break; }
        }
        closedir(dir);
        if (!ok) return false;
        return rmdir(rp) == 0;
    }
    return unlink(rp) == 0;
}

typedef struct {
    OvMoveProgress p;
    OvMovePumpFn pump;
    void *ctx;
    uint64_t start_ns;
    bool cancelled;
    uint8_t *buf;
} CopyCtx;

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static bool copy_file(CopyCtx *cc, const char *src, const char *dst) {
    char rs[OV_MAX_PATH + 64], rd[OV_MAX_PATH + 64];
    real_path(src, rs, sizeof(rs));
    real_path(dst, rd, sizeof(rd));
    FILE *in = fopen(rs, "rb");
    if (!in) return false;
    FILE *out = fopen(rd, "wb");
    if (!out) { fclose(in); return false; }
    snprintf(cc->p.current_file, sizeof(cc->p.current_file), "%s", base_of(src));
    bool ok = true;
    size_t n;
    while ((n = fread(cc->buf, 1, MOVE_BUF_SIZE, in)) > 0) {
        if (fwrite(cc->buf, 1, n, out) != n) { ok = false; break; }
        cc->p.bytes_done += (uint64_t)n;
        uint64_t el = now_ns() - cc->start_ns;
        if (el > 1000000ULL) cc->p.speed_mbps = ((double)cc->p.bytes_done / (1024.0 * 1024.0)) / ((double)el / 1e9);
        if (cc->pump && !cc->pump(cc->ctx, &cc->p)) { cc->cancelled = true; ok = false; break; }
    }
    if (ferror(in)) ok = false;
    if (fclose(out) != 0) ok = false;
    fclose(in);
    if (ok) {
        struct stat a, b;
        if (rstat(src, &a) != 0 || rstat(dst, &b) != 0 || a.st_size != b.st_size) ok = false;
    }
    if (ok) cc->p.files_done++;
    return ok;
}

static bool copy_tree(CopyCtx *cc, const char *src, const char *dst) {
    struct stat sb;
    if (rstat(src, &sb) != 0) return false;
    if (!S_ISDIR(sb.st_mode)) return copy_file(cc, src, dst);

    char rd[OV_MAX_PATH + 64];
    real_path(dst, rd, sizeof(rd));
    if (mkdir(rd, 0777) != 0 && errno != EEXIST) return false;

    char rs[OV_MAX_PATH + 64];
    real_path(src, rs, sizeof(rs));
    DIR *dir = opendir(rs);
    if (!dir) return false;
    bool ok = true;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        char ss[OV_MAX_PATH], ds[OV_MAX_PATH];
        ov_join_path(src, ent->d_name, ss, sizeof(ss));
        ov_join_path(dst, ent->d_name, ds, sizeof(ds));
        if (strlen(ss) >= OV_MAX_PATH - 1 || strlen(ds) >= OV_MAX_PATH - 1 || !copy_tree(cc, ss, ds)) { ok = false; break; }
    }
    closedir(dir);
    return ok;
}

static bool free_space_of(const char *logical_dir, uint64_t *out) {
    char rp[OV_MAX_PATH + 64];
    real_path(logical_dir, rp, sizeof(rp));
    struct statvfs vfs;
    if (statvfs(rp, &vfs) != 0) return false;
    *out = (uint64_t)vfs.f_bavail * (uint64_t)vfs.f_frsize;
    return true;
}

OvMoveResult ov_move_execute(const char *src, const char *dest_dir, bool root_user_unlocked,
                             OvMovePumpFn pump, void *pump_ctx, char *dst_out, size_t dst_sz) {
    char dst[OV_MAX_PATH];
    OvMoveResult chk = ov_move_check(src, dest_dir, root_user_unlocked, dst, sizeof(dst));
    if (chk != OV_MOVE_OK) return chk;
    if (dst_out && dst_sz) snprintf(dst_out, dst_sz, "%s", dst);

    char s[OV_MAX_PATH], d[OV_MAX_PATH];
    norm_copy(src, s, sizeof(s));
    norm_copy(dest_dir, d, sizeof(d));

    char rs[OV_MAX_PATH + 64], rd[OV_MAX_PATH + 64];
    real_path(s, rs, sizeof(rs));
    real_path(dst, rd, sizeof(rd));

    if (ov_move_device(s) == ov_move_device(d)) {
        // Re-check right before renaming so an existing item is never replaced.
        struct stat sb;
        if (stat(rd, &sb) == 0 || dest_name_taken(dst)) return OV_MOVE_EXISTS;
        if (rename(rs, rd) != 0) return OV_MOVE_FAILED;
        return OV_MOVE_OK;
    }

    // Cross-partition: copy, verify, then delete the source.
    uint64_t need = 0, freb = 0;
    uint32_t files = 0;
    count_tree(s, &need, &files);
    if (free_space_of(d, &freb) && freb < need + 1024 * 1024) return OV_MOVE_NO_SPACE;

    CopyCtx cc;
    memset(&cc, 0, sizeof(cc));
    cc.pump = pump;
    cc.ctx = pump_ctx;
    cc.start_ns = now_ns();
    cc.p.bytes_total = need;
    cc.p.files_total = files;
    cc.buf = (uint8_t *)malloc(MOVE_BUF_SIZE);
    if (!cc.buf) return OV_MOVE_COPY_FAILED;
    if (pump) pump(pump_ctx, &cc.p);

    bool ok = copy_tree(&cc, s, dst);
    free(cc.buf);
    if (!ok) {
        remove_tree(dst);
        return cc.cancelled ? OV_MOVE_CANCELLED : OV_MOVE_COPY_FAILED;
    }

    uint64_t got = 0, src_bytes = 0;
    uint32_t got_files = 0, src_files = 0;
    count_tree(dst, &got, &got_files);
    count_tree(s, &src_bytes, &src_files);
    if (got != src_bytes || got_files != src_files) {
        remove_tree(dst);
        return OV_MOVE_COPY_FAILED;
    }

    if (!remove_tree(s)) return OV_MOVE_COPIED_SRC_KEPT;
    return OV_MOVE_OK;
}

const char *ov_move_result_text(OvMoveResult r) {
    switch (r) {
    case OV_MOVE_OK: return "Moved";
    case OV_MOVE_SAME_PARENT: return "Already in this folder — nothing moved";
    case OV_MOVE_INTO_SELF: return "Cannot move a folder into itself or its own subfolder";
    case OV_MOVE_EXISTS: return "An item with this name already exists there — nothing overwritten";
    case OV_MOVE_PROTECTED: return "Protected location: cannot move this item here";
    case OV_MOVE_NOT_FOUND: return "Source or destination folder not found";
    case OV_MOVE_BAD_PATH: return "Invalid path";
    case OV_MOVE_NO_SPACE: return "Not enough free space on the destination";
    case OV_MOVE_CANCELLED: return "Move cancelled — source left untouched";
    case OV_MOVE_COPY_FAILED: return "Copy failed — source left untouched";
    case OV_MOVE_COPIED_SRC_KEPT: return "Copied, but the source could not be deleted (both copies kept)";
    case OV_MOVE_FAILED: return "Move failed";
    }
    return "Move failed";
}
