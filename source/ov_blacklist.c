#include "ov_blacklist.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <switch.h>

extern void app_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#ifdef __SWITCH2__
#define OV_BL_PFX          0x0400000000000000ULL
#else
#define OV_BL_PFX          0x0100000000000000ULL
#endif

#define OV_BL_SYSDATA_ID   (OV_BL_PFX | 0x828ULL)
#define OV_BL_BCAT_ID      (OV_BL_PFX | 0x102EULL)
#define OV_BL_BCAT_SAVE_ID 0x8000000000010005ULL

#define SAVE_BLACKLIST     "/directories/blacklist/files/blacklist.json"
#define SAVE_FILES_META    "/directories/blacklist/files.meta"
#define SAVE_DIRS_META     "/directories.meta"
#define SAVE_BL_DIR        "/directories/blacklist"

#define META_ENTRY         0x80u
#define DIR_META_ENTRY     0x40u
#define META_MAX           100u
#define META_SIZE_OFF      0x28u

static bool fs_not_found(Result rc) { return R_MODULE(rc) == 2 && R_DESCRIPTION(rc) == 1; }
static bool fs_exists(Result rc)    { return R_MODULE(rc) == 2 && R_DESCRIPTION(rc) == 2; }
static bool fs_in_use(Result rc)    { return R_MODULE(rc) == 2 && R_DESCRIPTION(rc) == 7; }

// ---- minimal strict JSON parser for top-level "version" and "records" count ----

static void skip_ws(const char *s, size_t n, size_t *p) {
    while (*p < n && ((unsigned char)s[*p] <= ' ')) (*p)++;
}

static bool skip_json_string(const char *s, size_t n, size_t *p, char *out, size_t outn) {
    if (*p >= n || s[*p] != '"') return false;
    (*p)++;
    size_t k = 0;
    while (*p < n) {
        char c = s[(*p)++];
        if (c == '"') {
            if (out && outn) out[k < outn ? k : outn - 1] = '\0';
            return true;
        }
        if (c == '\\') {
            if (*p >= n) return false;
            c = s[(*p)++];
        }
        if (out && k + 1 < outn) out[k++] = c;
    }
    return false;
}

static bool skip_json_value(const char *s, size_t n, size_t *p, int depth);

static bool skip_json_array(const char *s, size_t n, size_t *p, int depth, int *count_out) {
    if (*p >= n || s[*p] != '[' || depth > 32) return false;
    (*p)++;
    skip_ws(s, n, p);
    int cnt = 0;
    if (*p < n && s[*p] == ']') {
        (*p)++;
        if (count_out) *count_out = 0;
        return true;
    }
    while (*p < n) {
        if (!skip_json_value(s, n, p, depth + 1)) return false;
        cnt++;
        skip_ws(s, n, p);
        if (*p < n && s[*p] == ',') {
            (*p)++;
            skip_ws(s, n, p);
            continue;
        }
        if (*p < n && s[*p] == ']') {
            (*p)++;
            if (count_out) *count_out = cnt;
            return true;
        }
        return false;
    }
    return false;
}

static bool skip_json_object(const char *s, size_t n, size_t *p, int depth) {
    if (*p >= n || s[*p] != '{' || depth > 32) return false;
    (*p)++;
    skip_ws(s, n, p);
    if (*p < n && s[*p] == '}') { (*p)++; return true; }
    while (*p < n) {
        if (!skip_json_string(s, n, p, NULL, 0)) return false;
        skip_ws(s, n, p);
        if (*p >= n || s[*p] != ':') return false;
        (*p)++;
        skip_ws(s, n, p);
        if (!skip_json_value(s, n, p, depth + 1)) return false;
        skip_ws(s, n, p);
        if (*p < n && s[*p] == ',') {
            (*p)++;
            skip_ws(s, n, p);
            continue;
        }
        if (*p < n && s[*p] == '}') { (*p)++; return true; }
        return false;
    }
    return false;
}

static bool skip_json_value(const char *s, size_t n, size_t *p, int depth) {
    skip_ws(s, n, p);
    if (*p >= n) return false;
    char c = s[*p];
    if (c == '"') return skip_json_string(s, n, p, NULL, 0);
    if (c == '{') return skip_json_object(s, n, p, depth + 1);
    if (c == '[') return skip_json_array(s, n, p, depth + 1, NULL);
    if (c == '-' || isdigit((unsigned char)c)) {
        if (c == '-') (*p)++;
        if (*p >= n || !isdigit((unsigned char)s[*p])) return false;
        while (*p < n && isdigit((unsigned char)s[*p])) (*p)++;
        if (*p < n && s[*p] == '.') {
            (*p)++;
            while (*p < n && isdigit((unsigned char)s[*p])) (*p)++;
        }
        if (*p < n && (s[*p] == 'e' || s[*p] == 'E')) {
            (*p)++;
            if (*p < n && (s[*p] == '+' || s[*p] == '-')) (*p)++;
            while (*p < n && isdigit((unsigned char)s[*p])) (*p)++;
        }
        return true;
    }
    if (*p + 4 <= n && memcmp(s + *p, "true", 4) == 0)  { *p += 4; return true; }
    if (*p + 5 <= n && memcmp(s + *p, "false", 5) == 0) { *p += 5; return true; }
    if (*p + 4 <= n && memcmp(s + *p, "null", 4) == 0)  { *p += 4; return true; }
    return false;
}

static bool parse_blacklist_json(const char *s, size_t n, bool *has_ver, uint64_t *ver, int *records) {
    *has_ver = false;
    *ver = 0;
    *records = 0;
    size_t p = 0;
    skip_ws(s, n, &p);
    if (p >= n || s[p] != '{') return false;
    p++;
    skip_ws(s, n, &p);
    if (p < n && s[p] == '}') return true;

    while (p < n) {
        char key[64] = "";
        if (!skip_json_string(s, n, &p, key, sizeof(key))) return false;
        skip_ws(s, n, &p);
        if (p >= n || s[p] != ':') return false;
        p++;
        skip_ws(s, n, &p);

        if (strcmp(key, "version") == 0 && p < n && isdigit((unsigned char)s[p])) {
            uint64_t v = 0;
            while (p < n && isdigit((unsigned char)s[p])) {
                v = v * 10ULL + (uint64_t)(s[p] - '0');
                p++;
            }
            *has_ver = true;
            *ver = v;
        } else if (strcmp(key, "records") == 0 && p < n && s[p] == '[') {
            int cnt = 0;
            if (!skip_json_array(s, n, &p, 0, &cnt)) return false;
            *records = cnt;
        } else {
            if (!skip_json_value(s, n, &p, 0)) return false;
        }

        skip_ws(s, n, &p);
        if (p < n && s[p] == ',') {
            p++;
            skip_ws(s, n, &p);
            continue;
        }
        if (p < n && s[p] == '}') return true;
        return false;
    }
    return false;
}

// ---- FS & SD helpers ----

static bool write_sd_file(const char *path, const void *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = (len == 0) || (fwrite(data, 1, len, f) == len);
    return (fclose(f) == 0) && ok;
}

static bool ensure_backup_dirs(void) {
    mkdir("sdmc:/switch", 0777);
    mkdir("sdmc:/switch/ouncevault", 0777);
    mkdir(OV_BL_BACKUP_DIR, 0777);
    struct stat st;
    return stat(OV_BL_BACKUP_DIR, &st) == 0 && S_ISDIR(st.st_mode);
}

static Result read_save_file(FsFileSystem *fs, const char *p, u8 **data, u64 *len) {
    char path[FS_MAX_PATH] = {0};
    strncpy(path, p, sizeof(path) - 1);
    FsFile f;
    Result rc = fsFsOpenFile(fs, path, FsOpenMode_Read, &f);
    if (R_FAILED(rc)) return rc;
    s64 size = 0;
    rc = fsFileGetSize(&f, &size);
    u8 *buf = NULL;
    if (R_SUCCEEDED(rc) && (size < 0 || size > 16 * 1024 * 1024 || !(buf = malloc((size_t)size + 1))))
        rc = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    u64 got = 0;
    if (R_SUCCEEDED(rc) && size > 0)
        rc = fsFileRead(&f, 0, buf, (u64)size, FsReadOption_None, &got);
    fsFileClose(&f);
    if (R_FAILED(rc)) {
        free(buf);
        return rc;
    }
    buf[got] = 0;
    *data = buf;
    *len = got;
    return 0;
}

static Result make_save_dir(FsFileSystem *fs, const char *p) {
    char path[FS_MAX_PATH] = {0};
    strncpy(path, p, sizeof(path) - 1);
    Result rc = fsFsCreateDirectory(fs, path);
    return fs_exists(rc) ? 0 : rc;
}

static Result write_save_file_raw(FsFileSystem *fs, const char *p, const void *data, u64 len) {
    FsFile f;
    char path[FS_MAX_PATH] = {0};
    strncpy(path, p, sizeof(path) - 1);
    Result rc = fsFsOpenFile(fs, path, FsOpenMode_Write | FsOpenMode_Read, &f);
    if (fs_not_found(rc)) {
        rc = fsFsCreateFile(fs, path, 0, 0);
        if (R_SUCCEEDED(rc)) rc = fsFsOpenFile(fs, path, FsOpenMode_Write | FsOpenMode_Read, &f);
    }
    if (R_FAILED(rc)) return rc;
    s64 size = 0;
    rc = fsFileGetSize(&f, &size);
    if (R_SUCCEEDED(rc) && size != (s64)len) rc = fsFileSetSize(&f, (s64)len);
    if (R_SUCCEEDED(rc) && len > 0) rc = fsFileWrite(&f, 0, data, len, FsWriteOption_Flush);
    fsFileClose(&f);
    return rc;
}

static bool save_file_equals(FsFileSystem *fs, const char *p, const void *data, u64 len) {
    u8 *back = NULL;
    u64 back_len = 0;
    if (R_FAILED(read_save_file(fs, p, &back, &back_len))) return false;
    bool same = (back_len == len) && (len == 0 || memcmp(back, data, (size_t)len) == 0);
    free(back);
    return same;
}

static int backup_save_tree(FsFileSystem *fs, const char *src, const char *dst) {
    mkdir(dst, 0777);
    char path[FS_MAX_PATH] = {0};
    strncpy(path, src[0] ? src : "/", sizeof(path) - 1);
    FsDir d;
    Result rc = fsFsOpenDirectory(fs, path, FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles, &d);
    if (R_FAILED(rc)) {
        app_log("BL: backup_tree open %s failed rc=0x%x", path, rc);
        return -1;
    }
    FsDirectoryEntry *list = malloc(64 * sizeof(*list));
    int count = 0;
    s64 n = 0;
    while (list && count < 64 && R_SUCCEEDED(fsDirRead(&d, &n, 1, &list[count])) && n == 1) count++;
    fsDirClose(&d);
    if (!list) return -1;

    int total = 0;
    for (int i = 0; i < count && total >= 0; i++) {
        char s[FS_MAX_PATH], t[FS_MAX_PATH + 96];
        snprintf(s, sizeof(s), "%s/%s", src, list[i].name);
        snprintf(t, sizeof(t), "%s/%s", dst, list[i].name);
        if (list[i].type == FsDirEntryType_Dir) {
            int sub = backup_save_tree(fs, s, t);
            total = (sub < 0) ? -1 : (total + sub);
            continue;
        }
        u8 *data = NULL;
        u64 len = 0;
        rc = read_save_file(fs, s, &data, &len);
        if (R_FAILED(rc)) {
            app_log("BL: backup_tree read %s failed rc=0x%x", s, rc);
            total = -1;
            break;
        }
        bool ok = write_sd_file(t, data, (size_t)len);
        free(data);
        if (!ok) {
            app_log("BL: backup_tree write %s failed", t);
            total = -1;
            break;
        }
        total++;
    }
    free(list);
    return total;
}

// ---- BCAT meta file helpers (matching s8n/blacklist-tool) ----

typedef struct {
    const char *path;
    u32  esize;
    u8  *buf;
    u64  len;
    bool changed;
} BcatMeta;

static Result meta_load(FsFileSystem *fs, BcatMeta *m) {
    Result rc = read_save_file(fs, m->path, &m->buf, &m->len);
    if (fs_not_found(rc)) {
        m->buf = calloc(1, 4);
        if (!m->buf) return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
        m->buf[0] = 1;
        m->len = 4;
        m->changed = true;
        return 0;
    }
    if (R_FAILED(rc)) {
        app_log("BL: meta_load %s failed rc=0x%x", m->path, rc);
        return rc;
    }
    u32 ver = 0;
    if (m->len >= 4) memcpy(&ver, m->buf, 4);
    if (m->len < 4 || ver != 1 || ((m->len - 4) % m->esize) != 0 || ((m->len - 4) / m->esize) > META_MAX) {
        app_log("BL: meta_load %s unexpected format (len=%llu ver=%u)",
                m->path, (unsigned long long)m->len, ver);
        free(m->buf);
        m->buf = NULL;
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    return 0;
}

static u32 meta_count(const BcatMeta *m) {
    return (u32)((m->len - 4) / m->esize);
}

static u8 *meta_find(BcatMeta *m, const char *name) {
    for (u64 off = 4; off < m->len; off += m->esize) {
        if (strncasecmp((const char *)(m->buf + off), name, 0x20) == 0)
            return m->buf + off;
    }
    return NULL;
}

static u8 *meta_add(BcatMeta *m, const char *name) {
    if (meta_count(m) >= META_MAX) return NULL;
    u8 *b = realloc(m->buf, (size_t)(m->len + m->esize));
    if (!b) return NULL;
    m->buf = b;
    u8 *e = b + m->len;
    memset(e, 0, m->esize);
    strncpy((char *)e, name, 0x1f);
    m->len += m->esize;
    m->changed = true;
    return e;
}

static void meta_remove(BcatMeta *m, const char *name) {
    u8 *e = meta_find(m, name);
    if (!e) return;
    memmove(e, e + m->esize, (size_t)((m->buf + m->len) - (e + m->esize)));
    m->len -= m->esize;
    m->changed = true;
}

static Result commit_and_verify(FsFileSystem *fs, const BcatMeta *dirs, const BcatMeta *files,
                                const u8 *data, u64 len) {
    Result rc = fsFsCommit(fs);
    if (R_FAILED(rc)) {
        app_log("BL: fsFsCommit failed rc=0x%x", rc);
        return rc;
    }
    bool ok = (!dirs->changed  || save_file_equals(fs, dirs->path, dirs->buf, dirs->len)) &&
              (!files->changed || save_file_equals(fs, files->path, files->buf, files->len)) &&
              (!data           || save_file_equals(fs, SAVE_BLACKLIST, data, len));
    if (!ok) {
        app_log("BL: post-commit readback verification failed");
        return MAKERESULT(Module_Libnx, LibnxError_IoError);
    }
    return 0;
}

static Result write_save_blacklist(FsFileSystem *fs, const u8 *data, u64 len) {
    BcatMeta dirs  = { SAVE_DIRS_META,  DIR_META_ENTRY, NULL, 0, false };
    BcatMeta files = { SAVE_FILES_META, META_ENTRY,     NULL, 0, false };

    Result rc = meta_load(fs, &dirs);
    if (R_SUCCEEDED(rc)) rc = meta_load(fs, &files);
    if (R_SUCCEEDED(rc) && !meta_find(&dirs, "blacklist")) {
        app_log("BL: adding 'blacklist' to directories.meta");
        if (!meta_add(&dirs, "blacklist")) rc = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }
    u8 *e = NULL;
    if (R_SUCCEEDED(rc) && !(e = meta_find(&files, "blacklist.json"))) {
        app_log("BL: adding 'blacklist.json' to files.meta");
        if (!(e = meta_add(&files, "blacklist.json"))) rc = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }
    if (R_SUCCEEDED(rc)) {
        u64 old_size = 0, data_id = 0;
        memcpy(&old_size, e + META_SIZE_OFF, 8);
        memcpy(&data_id,  e + 0x20, 8);
        app_log("BL: files.meta data_id=%016llX size %llu -> %llu",
                (unsigned long long)data_id, (unsigned long long)old_size, (unsigned long long)len);
        if (old_size != len) {
            memcpy(e + META_SIZE_OFF, &len, 8);
            files.changed = true;
        }
    }
    if (R_SUCCEEDED(rc)) rc = make_save_dir(fs, "/directories");
    if (R_SUCCEEDED(rc)) rc = make_save_dir(fs, SAVE_BL_DIR);
    if (R_SUCCEEDED(rc)) rc = make_save_dir(fs, SAVE_BL_DIR "/files");
    if (R_SUCCEEDED(rc)) rc = write_save_file_raw(fs, SAVE_BLACKLIST, data, len);
    if (R_SUCCEEDED(rc) && files.changed) rc = write_save_file_raw(fs, files.path, files.buf, files.len);
    if (R_SUCCEEDED(rc) && dirs.changed)  rc = write_save_file_raw(fs, dirs.path, dirs.buf, dirs.len);
    if (R_SUCCEEDED(rc)) rc = commit_and_verify(fs, &dirs, &files, data, len);

    free(dirs.buf);
    free(files.buf);
    return rc;
}

static Result remove_save_blacklist(FsFileSystem *fs) {
    BcatMeta dirs  = { SAVE_DIRS_META,  DIR_META_ENTRY, NULL, 0, false };
    BcatMeta files = { SAVE_FILES_META, META_ENTRY,     NULL, 0, false };

    Result rc = meta_load(fs, &dirs);
    if (R_SUCCEEDED(rc)) rc = meta_load(fs, &files);
    if (R_SUCCEEDED(rc)) {
        files.changed = false;
        dirs.changed = false;
        meta_remove(&files, "blacklist.json");
        char path[FS_MAX_PATH] = SAVE_BLACKLIST;
        rc = fsFsDeleteFile(fs, path);
        if (fs_not_found(rc)) rc = 0;
    }
    if (R_SUCCEEDED(rc) && meta_count(&files) == 0) {
        app_log("BL: removing empty %s directory", SAVE_BL_DIR);
        char path[FS_MAX_PATH] = SAVE_BL_DIR;
        rc = fsFsDeleteDirectoryRecursively(fs, path);
        if (fs_not_found(rc)) rc = 0;
        files.changed = false;
        meta_remove(&dirs, "blacklist");
    } else if (R_SUCCEEDED(rc) && files.changed) {
        rc = write_save_file_raw(fs, files.path, files.buf, files.len);
    }
    if (R_SUCCEEDED(rc) && dirs.changed) {
        rc = write_save_file_raw(fs, dirs.path, dirs.buf, dirs.len);
    }
    if (R_SUCCEEDED(rc)) rc = commit_and_verify(fs, &dirs, &files, NULL, 0);

    free(dirs.buf);
    free(files.buf);
    return rc;
}

// ---- System Data & BCAT Save discovery ----

static bool read_sysdata_info(uint64_t *ver_out, int *recs_out, uint64_t *bytes_out, char *err, size_t errn) {
    Result rc = romfsMountFromDataArchive(OV_BL_SYSDATA_ID, NcmStorageId_BuiltInSystem, "ovbl828");
    if (R_FAILED(rc)) {
        app_log("BL: romfsMountFromDataArchive(%016llX) failed rc=0x%x",
                (unsigned long long)OV_BL_SYSDATA_ID, rc);
        if (err && errn) snprintf(err, errn, "Cannot mount System Data 0828 (rc=0x%x)", rc);
        return false;
    }
    FILE *f = fopen("ovbl828:/blacklist.json", "rb");
    if (!f) {
        romfsUnmount("ovbl828");
        app_log("BL: ovbl828:/blacklist.json not found");
        if (err && errn) snprintf(err, errn, "blacklist.json missing in System Data 0828");
        return false;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (n > 0 && n < 16 * 1024 * 1024) ? malloc((size_t)n + 1) : NULL;
    bool ok = false;
    if (buf && fread(buf, 1, (size_t)n, f) == (size_t)n) {
        buf[n] = '\0';
        bool has_v = false;
        uint64_t v = 0;
        int recs = 0;
        if (parse_blacklist_json(buf, (size_t)n, &has_v, &v, &recs) && has_v) {
            if (ver_out)   *ver_out   = v;
            if (recs_out)  *recs_out  = recs;
            if (bytes_out) *bytes_out = (uint64_t)n;
            ok = true;
        } else {
            app_log("BL: failed to parse version from 0828:/blacklist.json (%ld bytes)", n);
            if (err && errn) snprintf(err, errn, "Failed to parse version from 0828:/blacklist.json");
        }
    } else {
        app_log("BL: failed to read 0828:/blacklist.json (n=%ld)", n);
        if (err && errn) snprintf(err, errn, "Failed to read 0828:/blacklist.json");
    }
    free(buf);
    fclose(f);
    romfsUnmount("ovbl828");
    return ok;
}

static Result open_bcat_save(const FsSaveDataInfo *info, bool read_only, FsFileSystem *fs) {
    FsSaveDataAttribute attr = {0};
    attr.application_id      = info->application_id;
    attr.system_save_data_id = info->system_save_data_id;
    attr.save_data_type      = info->save_data_type;
    attr.save_data_index     = info->save_data_index;
    attr.uid                 = info->uid;

    bool is_sys = (info->save_data_type == FsSaveDataType_System ||
                   info->save_data_type == FsSaveDataType_SystemBcat);
    if (read_only) {
        Result rc = fsOpenReadOnlySaveDataFileSystem(fs, info->save_data_space_id, &attr);
        if (R_FAILED(rc) && is_sys && !fs_in_use(rc))
            rc = fsOpenSaveDataFileSystemBySystemSaveDataId(fs, info->save_data_space_id, &attr);
        return rc;
    }
    if (is_sys)
        return fsOpenSaveDataFileSystemBySystemSaveDataId(fs, info->save_data_space_id, &attr);
    return fsOpenSaveDataFileSystem(fs, info->save_data_space_id, &attr);
}

static bool find_bcat_save(FsSaveDataInfo *out_info) {
    static const FsSaveDataSpaceId spaces[] = {
        FsSaveDataSpaceId_User,
        FsSaveDataSpaceId_System,
        FsSaveDataSpaceId_SdUser,
    };
    FsSaveDataInfo found[8];
    int nfound = 0;

    for (size_t s = 0; s < sizeof(spaces) / sizeof(spaces[0]); s++) {
        FsSaveDataInfoReader r;
        Result rc = fsOpenSaveDataInfoReader(&r, spaces[s]);
        if (R_FAILED(rc)) continue;
        FsSaveDataInfo info;
        s64 n = 0;
        while (R_SUCCEEDED(fsSaveDataInfoReaderRead(&r, &info, 1, &n)) && n == 1) {
            if (info.system_save_data_id != OV_BL_BCAT_SAVE_ID &&
                info.save_data_id != OV_BL_BCAT_SAVE_ID &&
                info.application_id != OV_BL_BCAT_ID) {
                continue;
            }
            if (nfound < 8) found[nfound++] = info;
        }
        fsSaveDataInfoReaderClose(&r);
    }
    if (nfound == 0) return false;

    *out_info = found[0];
    // Prefer a save that already contains blacklist.json
    for (int i = 0; i < nfound; i++) {
        FsFileSystem fs;
        if (R_SUCCEEDED(open_bcat_save(&found[i], true, &fs))) {
            u8 *tmp = NULL;
            u64 tlen = 0;
            bool has = R_SUCCEEDED(read_save_file(&fs, SAVE_BLACKLIST, &tmp, &tlen));
            free(tmp);
            fsFsClose(&fs);
            if (has) {
                *out_info = found[i];
                break;
            }
        }
    }
    return true;
}

static void check_backup_state(bool *exists, bool *was_absent, uint64_t *bytes) {
    *exists = false;
    *was_absent = false;
    *bytes = 0;
    struct stat st;
    if (stat(OV_BL_BACKUP_ABSENT, &st) == 0) {
        *exists = true;
        *was_absent = true;
        return;
    }
    if (stat(OV_BL_BACKUP_ORIGINAL, &st) == 0 && st.st_size > 0) {
        *exists = true;
        *was_absent = false;
        *bytes = (uint64_t)st.st_size;
    }
}

// ---- Public API ----

void ov_blacklist_probe(OvBlacklistStatus *st) {
    memset(st, 0, sizeof(*st));
#ifdef OV_SWITCH1
    return;
#endif

    char err[128] = "";
    st->sysdata_ok = read_sysdata_info(&st->sysdata_version, &st->sysdata_records, &st->sysdata_bytes, err, sizeof(err));

    FsSaveDataInfo info;
    if (find_bcat_save(&info)) {
        st->bcat_save_found = true;
        st->bcat_save_id = info.save_data_id;
        FsFileSystem fs;
        Result rc = open_bcat_save(&info, true, &fs);
        if (R_SUCCEEDED(rc)) {
            u8 *data = NULL;
            u64 len = 0;
            rc = read_save_file(&fs, SAVE_BLACKLIST, &data, &len);
            if (R_SUCCEEDED(rc)) {
                st->bcat_has_file = true;
                st->bcat_bytes = len;
                bool has_v = false;
                uint64_t v = 0;
                int recs = 0;
                if (parse_blacklist_json((const char *)data, (size_t)len, &has_v, &v, &recs) && has_v) {
                    st->bcat_version = v;
                    st->bcat_records = recs;
                }
                free(data);
            }
            fsFsClose(&fs);
        } else if (fs_in_use(rc)) {
            st->bcat_open_busy = true;
        }
    }

    check_backup_state(&st->backup_exists, &st->backup_was_absent, &st->backup_bytes);

    if (st->sysdata_ok) {
        uint64_t top = st->sysdata_version;
        if (st->bcat_has_file && st->bcat_version > top) top = st->bcat_version;
        st->next_version = top + 1ULL;
        st->bcat_is_active = st->bcat_has_file && (st->bcat_version > st->sysdata_version);
        st->bcat_is_cleared = st->bcat_is_active && (st->bcat_records == 0);
    }

    app_log("BL probe: sys=%s(v%llu, %d recs) bcat_save=%s(%016llX) bcat_file=%s(v%llu, %d recs) backup=%s",
            st->sysdata_ok ? "ok" : "err", (unsigned long long)st->sysdata_version, st->sysdata_records,
            st->bcat_save_found ? "yes" : "no", (unsigned long long)st->bcat_save_id,
            st->bcat_has_file ? "yes" : "no", (unsigned long long)st->bcat_version, st->bcat_records,
            st->backup_exists ? (st->backup_was_absent ? "absent" : "orig") : "none");
}

bool ov_blacklist_clear(char *msg, size_t msgn) {
#ifdef OV_SWITCH1
    if (msg && msgn) snprintf(msg, msgn, "FunctionBlackList patcher is Switch 2 only (not needed on Switch 1).");
    return false;
#endif
    app_log("BL: === Clear FunctionBlackList started ===");
    uint64_t sys_v = 0, sys_bytes = 0;
    int sys_recs = 0;
    if (!read_sysdata_info(&sys_v, &sys_recs, &sys_bytes, msg, msgn)) {
        return false;
    }
    app_log("BL: System Data 0828 v%llu (%d records, %llu bytes)",
            (unsigned long long)sys_v, sys_recs, (unsigned long long)sys_bytes);

    FsSaveDataInfo info;
    if (!find_bcat_save(&info)) {
        app_log("BL: ERROR BCAT save %016llX not found", (unsigned long long)OV_BL_BCAT_SAVE_ID);
        if (msg && msgn) snprintf(msg, msgn, "BCAT save 8000000000010005 not found on this console.");
        return false;
    }

    FsFileSystem fs;
    Result rc = open_bcat_save(&info, false, &fs);
    if (R_FAILED(rc)) {
        app_log("BL: ERROR open_bcat_save RW failed rc=0x%x (space=%u type=%u)",
                rc, info.save_data_space_id, info.save_data_type);
        if (msg && msgn) {
            if (fs_in_use(rc))
                snprintf(msg, msgn, "BCAT save is busy (rc=0x%x). Reboot once and retry.", rc);
            else
                snprintf(msg, msgn, "Cannot open BCAT save for writing (rc=0x%x).", rc);
        }
        return false;
    }

    u8 *cur = NULL;
    u64 cur_len = 0;
    rc = read_save_file(&fs, SAVE_BLACKLIST, &cur, &cur_len);
    bool existed = R_SUCCEEDED(rc);
    if (!existed && !fs_not_found(rc)) {
        app_log("BL: ERROR reading existing %s rc=0x%x", SAVE_BLACKLIST, rc);
        fsFsClose(&fs);
        if (msg && msgn) snprintf(msg, msgn, "Failed to read existing BCAT blacklist (rc=0x%x).", rc);
        return false;
    }

    uint64_t top = sys_v;
    if (existed) {
        bool has_cv = false;
        uint64_t cv = 0;
        int crecs = 0;
        if (parse_blacklist_json((const char *)cur, (size_t)cur_len, &has_cv, &cv, &crecs) && has_cv) {
            app_log("BL: existing BCAT blacklist v%llu (%d records, %llu bytes)",
                    (unsigned long long)cv, crecs, (unsigned long long)cur_len);
            if (cv > top) top = cv;
        }
    } else {
        app_log("BL: BCAT save currently has no blacklist.json");
    }

    // Automatic backup before first modification (never overwrite original backup)
    if (!ensure_backup_dirs()) {
        app_log("BL: ERROR cannot create backup dir %s", OV_BL_BACKUP_DIR);
        free(cur);
        fsFsClose(&fs);
        if (msg && msgn) snprintf(msg, msgn, "Cannot create SD backup folder %s", OV_BL_BACKUP_DIR);
        return false;
    }

    bool bk_exists = false, bk_absent = false;
    uint64_t bk_bytes = 0;
    check_backup_state(&bk_exists, &bk_absent, &bk_bytes);
    if (!bk_exists) {
        app_log("BL: backing up BCAT save tree to %s", OV_BL_BACKUP_SNAPSHOT);
        int nfiles = backup_save_tree(&fs, "", OV_BL_BACKUP_SNAPSHOT);
        if (nfiles < 0) {
            app_log("BL: ERROR save snapshot backup failed; aborting write");
            free(cur);
            fsFsClose(&fs);
            if (msg && msgn) snprintf(msg, msgn, "Backup failed - aborted without modifying NAND.");
            return false;
        }
        app_log("BL: backed up %d file(s) from BCAT save", nfiles);

        if (existed) {
            if (!write_sd_file(OV_BL_BACKUP_ORIGINAL, cur, (size_t)cur_len)) {
                app_log("BL: ERROR writing %s; aborting write", OV_BL_BACKUP_ORIGINAL);
                free(cur);
                fsFsClose(&fs);
                if (msg && msgn) snprintf(msg, msgn, "Cannot write original backup to SD - aborted.");
                return false;
            }
            app_log("BL: saved original BCAT blacklist (%llu bytes) to %s",
                    (unsigned long long)cur_len, OV_BL_BACKUP_ORIGINAL);
        } else {
            static const char note[] =
                "OunceVault added blacklist.json to a BCAT save that previously had none.\n"
                "Restore Backup removes it and cleans up files.meta / directories.meta.\n";
            if (!write_sd_file(OV_BL_BACKUP_ABSENT, note, sizeof(note) - 1)) {
                app_log("BL: ERROR writing %s; aborting write", OV_BL_BACKUP_ABSENT);
                free(cur);
                fsFsClose(&fs);
                if (msg && msgn) snprintf(msg, msgn, "Cannot write backup marker to SD - aborted.");
                return false;
            }
            app_log("BL: recorded absent marker at %s", OV_BL_BACKUP_ABSENT);
        }
    } else {
        app_log("BL: existing original backup preserved at %s", OV_BL_BACKUP_DIR);
    }

    free(cur);
    cur = NULL;

    uint64_t new_v = top + 1ULL;
    char body[256];
    int blen = snprintf(body, sizeof(body),
                        "{\n    \"compatibility_version\": 1,\n    \"version\": %llu,\n    \"records\": []\n}\n",
                        (unsigned long long)new_v);
    if (blen <= 0 || blen >= (int)sizeof(body)) {
        fsFsClose(&fs);
        if (msg && msgn) snprintf(msg, msgn, "Internal buffer error formatting blacklist JSON.");
        return false;
    }

    rc = write_save_blacklist(&fs, (const u8 *)body, (u64)blen);
    fsFsClose(&fs);
    if (R_FAILED(rc)) {
        app_log("BL: ERROR write_save_blacklist failed rc=0x%x", rc);
        if (msg && msgn) snprintf(msg, msgn, "Failed to write/commit BCAT blacklist (rc=0x%x).", rc);
        return false;
    }

    app_log("BL: SUCCESS wrote empty blacklist v%llu (%d bytes) and verified readback!",
            (unsigned long long)new_v, blen);
    if (msg && msgn)
        snprintf(msg, msgn, "FunctionBlackList cleared (v%llu)! Reboot Switch 2 once to apply.",
                 (unsigned long long)new_v);
    return true;
}

bool ov_blacklist_restore(char *msg, size_t msgn) {
#ifdef OV_SWITCH1
    if (msg && msgn) snprintf(msg, msgn, "FunctionBlackList patcher is Switch 2 only (not needed on Switch 1).");
    return false;
#endif
    app_log("BL: === Restore FunctionBlackList backup started ===");
    bool bk_exists = false, bk_absent = false;
    uint64_t bk_bytes = 0;
    check_backup_state(&bk_exists, &bk_absent, &bk_bytes);
    if (!bk_exists) {
        app_log("BL: ERROR no backup found in %s", OV_BL_BACKUP_DIR);
        if (msg && msgn) snprintf(msg, msgn, "No backup found in %s.", OV_BL_BACKUP_DIR);
        return false;
    }

    u8 *data = NULL;
    size_t len = 0;
    if (!bk_absent) {
        FILE *f = fopen(OV_BL_BACKUP_ORIGINAL, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (n > 0 && n < 16 * 1024 * 1024) {
                data = malloc((size_t)n);
                if (data && fread(data, 1, (size_t)n, f) == (size_t)n) {
                    len = (size_t)n;
                } else {
                    free(data);
                    data = NULL;
                }
            }
            fclose(f);
        }
        if (!data) {
            app_log("BL: ERROR reading backup file %s", OV_BL_BACKUP_ORIGINAL);
            if (msg && msgn) snprintf(msg, msgn, "Failed to read backup file from SD.");
            return false;
        }
    }

    FsSaveDataInfo info;
    if (!find_bcat_save(&info)) {
        free(data);
        app_log("BL: ERROR BCAT save %016llX not found", (unsigned long long)OV_BL_BCAT_SAVE_ID);
        if (msg && msgn) snprintf(msg, msgn, "BCAT save 8000000000010005 not found.");
        return false;
    }

    FsFileSystem fs;
    Result rc = open_bcat_save(&info, false, &fs);
    if (R_FAILED(rc)) {
        free(data);
        app_log("BL: ERROR open_bcat_save RW failed rc=0x%x", rc);
        if (msg && msgn) {
            if (fs_in_use(rc))
                snprintf(msg, msgn, "BCAT save is busy (rc=0x%x). Reboot once and retry.", rc);
            else
                snprintf(msg, msgn, "Cannot open BCAT save for restore (rc=0x%x).", rc);
        }
        return false;
    }

    if (bk_absent) {
        app_log("BL: removing added blacklist.json (BCAT save originally had none)");
        rc = remove_save_blacklist(&fs);
    } else {
        app_log("BL: restoring original blacklist.json (%zu bytes)", len);
        rc = write_save_blacklist(&fs, data, (u64)len);
    }
    fsFsClose(&fs);
    free(data);

    if (R_FAILED(rc)) {
        app_log("BL: ERROR restore failed rc=0x%x", rc);
        if (msg && msgn) snprintf(msg, msgn, "Restore failed (rc=0x%x).", rc);
        return false;
    }

    if (bk_absent) remove(OV_BL_BACKUP_ABSENT);
    app_log("BL: SUCCESS backup restored! Reboot Switch 2 once to apply.");
    if (msg && msgn)
        snprintf(msg, msgn, "FunctionBlackList backup restored! Reboot Switch 2 once to apply.");
    return true;
}

int ov_blacklist_auto_clear_on_install(char *note, size_t note_size) {
    if (note && note_size) note[0] = '\0';
#ifdef OV_SWITCH1
    return 0;
#endif

    OvBlacklistStatus st;
    ov_blacklist_probe(&st);

    // Fast no-op: BCAT override is active and empty (already cleared on this console).
    if (st.bcat_is_cleared) {
        app_log("BL auto: BCAT blacklist already cleared (v%llu, 0 records) - no write needed",
                (unsigned long long)st.bcat_version);
        return 0;
    }

    if (!st.sysdata_ok) {
        app_log("BL auto: System Data 0828 unreadable - auto-clear skipped (install unaffected)");
        return -1;
    }
    if (st.sysdata_records <= 0) {
        app_log("BL auto: system FunctionBlackList has no records - nothing to clear");
        return 0;
    }

    // Not cleared yet: BCAT file absent, still has records, or its version does not
    // override the system list (bcat_version <= sysdata_version).
    bool not_cleared = !st.bcat_has_file || st.bcat_records > 0 ||
                       st.bcat_version <= st.sysdata_version;
    if (!not_cleared) {
        return 0;
    }

    if (!st.bcat_save_found) {
        app_log("BL auto: BCAT save %016llX not found - auto-clear skipped (install unaffected)",
                (unsigned long long)OV_BL_BCAT_SAVE_ID);
        return -1;
    }
    if (st.bcat_open_busy) {
        app_log("BL auto: BCAT save is busy - auto-clear skipped (install unaffected)");
        return -1;
    }

    app_log("BL auto: system list v%llu has %d records and BCAT override is not cleared "
            "(file=%s v%llu, %d recs) - clearing automatically after install",
            (unsigned long long)st.sysdata_version, st.sysdata_records,
            st.bcat_has_file ? "yes" : "no", (unsigned long long)st.bcat_version, st.bcat_records);

    // ov_blacklist_clear() creates the SD backup first and aborts without writing if it fails.
    char msg[320] = "";
    if (!ov_blacklist_clear(msg, sizeof(msg))) {
        app_log("BL auto: clear failed: %s (install unaffected)", msg[0] ? msg : "unknown error");
        return -1;
    }

    app_log("BL auto: %s", msg);
    if (note && note_size)
        snprintf(note, note_size, "FunctionBlackList auto-cleared (reboot once to apply).");
    return 1;
}
