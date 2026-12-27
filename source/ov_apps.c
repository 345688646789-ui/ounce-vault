#include "ov_apps.h"
#include "nsp_core.h"
#include <switch.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define COPY_CHUNK (1024 * 1024)

static bool ends_nro(const char *n) {
    size_t l = strlen(n);
    return l > 4 && strcasecmp(n + l - 4, ".nro") == 0;
}

static int app_cmp(const void *a, const void *b) {
    return strcasecmp(((const OvApp *)a)->rel, ((const OvApp *)b)->rel);
}

bool ov_nro_read_meta(const char *path, OvApp *out) {
    NspNroMeta m;
    char err[200];
    memset(&m, 0, sizeof(m));
    bool ok = nsp_parse_nro_file(path, path, &m, NULL, NULL, err, sizeof(err));
    out->valid_nro = ok;
    out->has_nacp = ok && m.has_aset;
    if (ok) {
        snprintf(out->title, sizeof(out->title), "%s", m.name);
        snprintf(out->author, sizeof(out->author), "%s", m.author);
        snprintf(out->version, sizeof(out->version), "%s", m.version);
    } else {
        snprintf(out->title, sizeof(out->title), "%s", out->file);
        out->author[0] = 0;
        out->version[0] = 0;
    }
    return ok;
}

static void scan_dir(OvAppList *list, const char *dir, const char *rel, int depth) {
    if (depth > 4 || list->count >= OV_MAX_APPS) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && list->count < OV_MAX_APPS) {
        if (e->d_name[0] == '.') continue;
        char full[512], r[400];
        snprintf(full, sizeof(full), "%s/%s", dir, e->d_name);
        if (rel[0]) snprintf(r, sizeof(r), "%s/%s", rel, e->d_name);
        else snprintf(r, sizeof(r), "%s", e->d_name);
        struct stat sb;
        if (stat(full, &sb) != 0) continue;
        if (S_ISDIR(sb.st_mode)) {
            scan_dir(list, full, r, depth + 1);
        } else if (ends_nro(e->d_name)) {
            OvApp *a = &list->apps[list->count];
            memset(a, 0, sizeof(*a));
            snprintf(a->rel, sizeof(a->rel), "%s", r);
            snprintf(a->path, sizeof(a->path), "%s", full);
            snprintf(a->file, sizeof(a->file), "%s", e->d_name);
            a->size = (uint64_t)sb.st_size;
            ov_nro_read_meta(full, a);
            list->count++;
        }
    }
    closedir(d);
}

void ov_apps_scan(OvAppList *list, bool user_mounted) {
    memset(list, 0, sizeof(*list));
    list->user_mounted = user_mounted;
    if (!user_mounted) return;
    struct stat sb;
    if (stat("user:/project_spider", &sb) != 0) mkdir("user:/project_spider", 0777);
    if (stat(OV_APPS_DIR, &sb) != 0) mkdir(OV_APPS_DIR, 0777);
    list->dir_ok = (stat(OV_APPS_DIR, &sb) == 0 && S_ISDIR(sb.st_mode));
    if (!list->dir_ok) return;
    scan_dir(list, OV_APPS_DIR, "", 0);
    if (list->count > 1) qsort(list->apps, (size_t)list->count, sizeof(OvApp), app_cmp);
}

bool ov_device_mounted(const char *device) {
    return fsdevGetDeviceFileSystem(device) != NULL;
}

uint64_t ov_free_space(const char *device) {
    FsFileSystem *fs = fsdevGetDeviceFileSystem(device);
    s64 v = 0;
    if (!fs || R_FAILED(fsFsGetFreeSpace(fs, "/", &v)) || v < 0) return 0;
    return (uint64_t)v;
}

static uint64_t file_size_of(const char *p, bool *exists) {
    struct stat sb;
    if (stat(p, &sb) != 0) { if (exists) *exists = false; return 0; }
    if (exists) *exists = true;
    return (uint64_t)sb.st_size;
}

bool ov_stage_run_slot(const char *src, OvCopyPump pump, void *ctx, char *err, size_t errn) {
    err[0] = 0;
    OvApp meta;
    memset(&meta, 0, sizeof(meta));
    snprintf(meta.file, sizeof(meta.file), "%s", src);
    if (!ov_nro_read_meta(src, &meta)) {
        snprintf(err, errn, "Not a valid NRO0 file");
        return false;
    }
    bool ex = false;
    uint64_t src_size = file_size_of(src, &ex);
    if (!ex || src_size == 0) { snprintf(err, errn, "Cannot read source file"); return false; }
    if (!ov_device_mounted("sdmc")) { snprintf(err, errn, "SD card is not mounted"); return false; }

    mkdir("sdmc:/switch", 0777);
    // Space check: free space + what the old slot already occupies.
    uint64_t freen = ov_free_space("sdmc");
    uint64_t old1 = file_size_of(OV_RUN_SLOT, NULL), old2 = file_size_of(OV_RUN_SLOT_TMP, NULL);
    if (freen + old1 + old2 < src_size + (4ULL << 20)) {
        snprintf(err, errn, "Not enough free space on SD card");
        return false;
    }

    FILE *in = fopen(src, "rb");
    if (!in) { snprintf(err, errn, "Cannot open source: %s", strerror(errno)); return false; }
    unlink(OV_RUN_SLOT_TMP);
    FILE *out = fopen(OV_RUN_SLOT_TMP, "wb");
    if (!out) { fclose(in); snprintf(err, errn, "Cannot create %s", OV_RUN_SLOT_TMP); return false; }

    uint8_t *buf = (uint8_t *)malloc(COPY_CHUNK);
    if (!buf) { fclose(in); fclose(out); unlink(OV_RUN_SLOT_TMP); snprintf(err, errn, "Out of memory"); return false; }

    uint64_t done = 0;
    bool ok = true;
    if (pump) pump(ctx, 0, src_size);
    for (;;) {
        size_t n = fread(buf, 1, COPY_CHUNK, in);
        if (n == 0) { if (ferror(in)) { ok = false; snprintf(err, errn, "Read error on source"); } break; }
        if (fwrite(buf, 1, n, out) != n) { ok = false; snprintf(err, errn, "Write error on SD card"); break; }
        done += n;
        if (pump && !pump(ctx, done, src_size)) { ok = false; snprintf(err, errn, "Cancelled"); break; }
    }
    free(buf);
    fclose(in);
    if (fflush(out) != 0) { ok = false; snprintf(err, errn, "Flush error on SD card"); }
    fclose(out);

    if (ok && done != src_size) { ok = false; snprintf(err, errn, "Copied %llu of %llu bytes", (unsigned long long)done, (unsigned long long)src_size); }
    if (ok) {
        uint64_t ps = file_size_of(OV_RUN_SLOT_TMP, &ex);
        if (!ex || ps != src_size) { ok = false; snprintf(err, errn, "Size verification failed"); }
    }
    if (ok) {
        OvApp chk;
        memset(&chk, 0, sizeof(chk));
        if (!ov_nro_read_meta(OV_RUN_SLOT_TMP, &chk)) { ok = false; snprintf(err, errn, "Copied file lost NRO0 header"); }
    }
    if (!ok) { unlink(OV_RUN_SLOT_TMP); return false; }

    unlink(OV_RUN_SLOT);
    if (rename(OV_RUN_SLOT_TMP, OV_RUN_SLOT) != 0) {
        unlink(OV_RUN_SLOT_TMP);
        snprintf(err, errn, "Cannot replace %s", OV_RUN_SLOT);
        return false;
    }
    fsdevCommitDevice("sdmc");
    uint64_t fs2 = file_size_of(OV_RUN_SLOT, &ex);
    if (!ex || fs2 != src_size) { snprintf(err, errn, "Final size verification failed"); return false; }
    return true;
}
