#include "ov_fs.h"
#include "ov_safety.h"
#include "ov_protect.h"
#include <switch.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define COPY_BUF_SIZE (1024 * 1024) // 1 MB chunk buffer

static bool g_user_mounted = false;

static int cmp_ci(const char *a, const char *b) {
    while (*a && *b) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        ++a; ++b;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

static int entry_cmp(const void *pa, const void *pb) {
    const FileEntry *a = (const FileEntry *)pa;
    const FileEntry *b = (const FileEntry *)pb;
    // Pin project_spider Safe Zone root to top of user:/
    if (a->is_safe_zone_root != b->is_safe_zone_root) {
        return a->is_safe_zone_root ? -1 : 1;
    }
    if (a->is_dir != b->is_dir) {
        return a->is_dir ? -1 : 1;
    }
    return cmp_ci(a->name, b->name);
}

void ov_fs_init(AppState *st) {
    // STRICT NAND SAFETY: Mount ONLY FsBisPartitionId_User (partition 30).
    // NEVER open System, BootPartition*, Calibration*, SafeMode, or any other BIS partition.
    FsFileSystem user_fs;
    memset(&user_fs, 0, sizeof(user_fs));
#ifdef OV_SWITCH1
    (void)user_fs;
    Result rc = MAKERESULT(Module_Libnx, LibnxError_NotFound);
#else
    Result rc = fsOpenBisFileSystem(&user_fs, FsBisPartitionId_User, "");
#endif
    if (R_SUCCEEDED(rc)) {
        int m = fsdevMountDevice("user", user_fs);
        if (m != -1) {
            g_user_mounted = true;
            st->user_info.mounted = true;
            st->user_info.mount_error = 0;
        } else {
            fsFsClose(&user_fs);
            g_user_mounted = false;
            st->user_info.mounted = false;
            st->user_info.mount_error = 0xE0010001u;
        }
    } else {
        g_user_mounted = false;
        st->user_info.mounted = false;
        st->user_info.mount_error = (uint32_t)rc;
    }

    FsFileSystem *sd_fs = fsdevGetDeviceFileSystem("sdmc");
    st->sd_info.mounted = (sd_fs != NULL);
    st->sd_info.mount_error = sd_fs ? 0 : 0xE0010002u;

    snprintf(st->cur_path[TAB_USER], OV_MAX_PATH, "user:/");
    snprintf(st->cur_path[TAB_SD],   OV_MAX_PATH, "sdmc:/");
    snprintf(st->cur_path[TAB_USER_ROOT], OV_MAX_PATH, "user:/");

    if (g_user_mounted) {
        ov_fs_ensure_safe_zone();
    } else {
        st->active_tab = TAB_SD;
    }
    ov_fs_refresh_space(st);
}

void ov_fs_exit(AppState *st) {
    if (g_user_mounted) {
        fsdevUnmountDevice("user");
        g_user_mounted = false;
        if (st) st->user_info.mounted = false;
    }
}

void ov_fs_refresh_space(AppState *st) {
    if (g_user_mounted) {
        FsFileSystem *ufs = fsdevGetDeviceFileSystem("user");
        if (ufs) {
            s64 free_b = 0, total_b = 0;
            if (R_SUCCEEDED(fsFsGetFreeSpace(ufs, "/", &free_b)))  st->user_info.free_bytes = (uint64_t)free_b;
            if (R_SUCCEEDED(fsFsGetTotalSpace(ufs, "/", &total_b))) st->user_info.total_bytes = (uint64_t)total_b;
        }
    }
    FsFileSystem *sfs = fsdevGetDeviceFileSystem("sdmc");
    if (sfs) {
        s64 free_b = 0, total_b = 0;
        if (R_SUCCEEDED(fsFsGetFreeSpace(sfs, "/", &free_b)))  st->sd_info.free_bytes = (uint64_t)free_b;
        if (R_SUCCEEDED(fsFsGetTotalSpace(sfs, "/", &total_b))) st->sd_info.total_bytes = (uint64_t)total_b;
    }
}

bool ov_fs_ensure_safe_zone(void) {
    if (!g_user_mounted) return false;
    struct stat sb;
    if (stat(OV_SAFE_ZONE_ROOT, &sb) == 0 && S_ISDIR(sb.st_mode)) {
        return true;
    }
    if (mkdir(OV_SAFE_ZONE_ROOT, 0777) == 0 || errno == EEXIST) {
        return true;
    }
    return false;
}

bool ov_fs_mkdir_p_safe(const char *dir_path) {
    if (!dir_path || !ov_can_write_in_dir(dir_path)) return false;

    char tmp[OV_MAX_PATH];
    ov_normalize_path(dir_path, tmp, sizeof(tmp));

    // Find start after device prefix ("user:/" or "sdmc:/")
    char *colon = strchr(tmp, ':');
    if (!colon || colon[1] != '/') return false;
    char *p = colon + 2;

    while (*p) {
        if (*p == '/') {
            *p = '\0';
            if (ov_can_write_in_dir(tmp)) {
                mkdir(tmp, 0777);
            }
            *p = '/';
        }
        ++p;
    }
    if (mkdir(tmp, 0777) == 0 || errno == EEXIST) return true;
    struct stat sb;
    return (stat(tmp, &sb) == 0 && S_ISDIR(sb.st_mode));
}

void ov_fs_list_dir(AppState *st) {
    st->entry_count = 0;
    st->selected = 0;
    st->scroll_offset = 0;

    const char *cur = st->cur_path[st->active_tab];
    if ((st->active_tab == TAB_USER || st->active_tab == TAB_USER_ROOT) && !st->user_info.mounted) return;
    if (st->active_tab == TAB_SD && !st->sd_info.mounted) return;

    DIR *d = opendir(cur);
    if (!d) return;

    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && st->entry_count < OV_MAX_ENTRIES) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;

        FileEntry *fe = &st->entries[st->entry_count];
        memset(fe, 0, sizeof(*fe));
        snprintf(fe->name, sizeof(fe->name), "%s", ent->d_name);

        char full[OV_MAX_PATH];
        ov_join_path(cur, ent->d_name, full, sizeof(full));

        struct stat sb;
        if (stat(full, &sb) == 0) {
            fe->is_dir = S_ISDIR(sb.st_mode);
            fe->size = fe->is_dir ? 0 : (uint64_t)sb.st_size;
        } else {
            fe->is_dir = (ent->d_type == DT_DIR);
            fe->size = 0;
        }

        if (st->active_tab == TAB_USER) {
            fe->is_safe_zone_root = (strcmp(cur, "user:/") == 0 && strcmp(fe->name, "project_spider") == 0 && fe->is_dir);
            fe->is_protected = ov_is_protected_user_entry(cur, fe->name);
        } else if (st->active_tab == TAB_USER_ROOT) {
            fe->is_safe_zone_root = (strcmp(cur, "user:/") == 0 && strcmp(fe->name, "project_spider") == 0 && fe->is_dir);
            fe->is_protected = false; // unlocked root USER NAND for this session
        }
        st->entry_count++;
    }
    closedir(d);

    if (st->entry_count > 1) {
        qsort(st->entries, (size_t)st->entry_count, sizeof(FileEntry), entry_cmp);
    }
}

static bool delete_path_unchecked_gate(const char *full_path) {
    struct stat sb;
    if (stat(full_path, &sb) != 0) return false;
    if (S_ISDIR(sb.st_mode)) {
        Result rc = fsdevDeleteDirectoryRecursively(full_path);
        return R_SUCCEEDED(rc);
    }
    return unlink(full_path) == 0;
}

bool ov_fs_delete_safe(const char *full_path) {
    // Hard safety gate: NEVER delete outside user:/project_spider/* on user:, or sdmc:/ root
    if (ov_path_is_delete_protected(full_path, NULL, 0)) return false;
    if (!ov_can_delete_path(full_path)) return false;
    return delete_path_unchecked_gate(full_path);
}

bool ov_fs_delete_user_root(const char *full_path) {
    if (ov_path_is_delete_protected(full_path, NULL, 0)) return false;
    if (!ov_is_root_user_nand_child(full_path)) return false;
    return delete_path_unchecked_gate(full_path);
}

static void count_tree(const char *path, uint64_t *total_bytes, uint32_t *total_files) {
    struct stat sb;
    if (stat(path, &sb) != 0) return;
    if (S_ISDIR(sb.st_mode)) {
        DIR *d = opendir(path);
        if (!d) return;
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
            char sub[OV_MAX_PATH];
            ov_join_path(path, ent->d_name, sub, sizeof(sub));
            count_tree(sub, total_bytes, total_files);
        }
        closedir(d);
    } else {
        *total_bytes += (uint64_t)sb.st_size;
        (*total_files)++;
    }
}

static bool copy_single_file(AppState *st, const char *src, const char *dst, uint8_t *buf,
                             uint64_t start_ticks, OvProgressPumpFn pump_fn, void *pump_ctx) {
    if (!ov_is_user_safe_zone_child(dst)) return false;

    FILE *fin = fopen(src, "rb");
    if (!fin) return false;

    if (ov_path_is_delete_protected(dst, NULL, 0)) {
        fclose(fin);
        return false;
    }
    FILE *fout = fopen(dst, "wb");
    if (!fout) {
        fclose(fin);
        return false;
    }

    const char *base = strrchr(src, '/');
    snprintf(st->progress.current_file, sizeof(st->progress.current_file), "%s", base ? base + 1 : src);

    bool ok = true;
    size_t nread;
    while ((nread = fread(buf, 1, COPY_BUF_SIZE, fin)) > 0) {
        if (fwrite(buf, 1, nread, fout) != nread) {
            ok = false;
            break;
        }
        st->progress.bytes_done += (uint64_t)nread;

        uint64_t elapsed_ns = armTicksToNs(armGetSystemTick() - start_ticks);
        if (elapsed_ns > 1000000ULL) {
            double sec = (double)elapsed_ns / 1e9;
            st->progress.speed_mbps = ((double)st->progress.bytes_done / (1024.0 * 1024.0)) / sec;
        }

        if (pump_fn && !pump_fn(pump_ctx)) {
            st->progress.cancel_requested = true;
            ok = false;
            break;
        }
    }

    fclose(fin);
    fclose(fout);
    if (!ok) {
        unlink(dst);
    } else {
        st->progress.files_done++;
    }
    return ok;
}

static bool copy_tree_rec(AppState *st, const char *src, const char *dst, uint8_t *buf,
                          uint64_t start_ticks, OvProgressPumpFn pump_fn, void *pump_ctx) {
    if (!ov_is_user_safe_zone_child(dst)) return false;

    struct stat sb;
    if (stat(src, &sb) != 0) return false;

    if (S_ISDIR(sb.st_mode)) {
        if (!ov_fs_mkdir_p_safe(dst)) return false;
        DIR *d = opendir(src);
        if (!d) return false;
        struct dirent *ent;
        bool ok = true;
        while ((ent = readdir(d)) != NULL) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
            char ssub[OV_MAX_PATH], dsub[OV_MAX_PATH];
            ov_join_path(src, ent->d_name, ssub, sizeof(ssub));
            ov_join_path(dst, ent->d_name, dsub, sizeof(dsub));
            if (!copy_tree_rec(st, ssub, dsub, buf, start_ticks, pump_fn, pump_ctx)) {
                ok = false;
                break;
            }
        }
        closedir(d);
        return ok;
    } else {
        return copy_single_file(st, src, dst, buf, start_ticks, pump_fn, pump_ctx);
    }
}

bool ov_fs_copy_to_safe_zone(AppState *st, const char *src_path, const char *dst_path,
                             OvProgressPumpFn pump_fn, void *pump_ctx) {
    if (!g_user_mounted) return false;
    if (!ov_fs_ensure_safe_zone()) return false;
    if (!ov_is_user_safe_zone_child(dst_path)) return false;

    uint8_t *buf = (uint8_t *)malloc(COPY_BUF_SIZE);
    if (!buf) return false;

    memset(&st->progress, 0, sizeof(st->progress));
    st->progress.active = true;
    snprintf(st->progress.title, sizeof(st->progress.title), "Copying to user:/project_spider/");
    count_tree(src_path, &st->progress.bytes_total, &st->progress.files_total);

    if (pump_fn) pump_fn(pump_ctx);

    uint64_t start_ticks = armGetSystemTick();
    bool ok = copy_tree_rec(st, src_path, dst_path, buf, start_ticks, pump_fn, pump_ctx);

    free(buf);
    st->progress.active = false;
    ov_fs_refresh_space(st);
    return ok;
}
