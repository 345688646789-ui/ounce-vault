#include "ov_mtp.h"
#include "ov_keyscan.h"
extern "C" void app_log(const char *fmt, ...);
#include "ov_fs.h"
#include "ov_safety.h"
#include "ov_protect.h"
#include "ov_nup.h"
#include "ov_stream_probe.h"
#include "ov_turbo.h"
#include "nup_stream.h"
#include "sha256.h"
#include <haze.h>
#include <switch.h>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include <thread>
#include <chrono>
#include <strings.h>

#ifdef OV_MTP_HOST_TEST
int ov_mtp_host_chunk_test();
#endif

namespace {

constexpr s64 kBigFileThreshold = 0xFFFF0000LL; // FAT32 split threshold (~4 GiB - 64 KiB)

static bool is_potential_big_file_ext(const char *path) {
    if (!path) return false;
    const char *dot = std::strrchr(path, '.');
    if (!dot) return false;
    return strcasecmp(dot, ".nup") == 0 || strcasecmp(dot, ".nsp") == 0 ||
           strcasecmp(dot, ".nsz") == 0 || strcasecmp(dot, ".xci") == 0 ||
           strcasecmp(dot, ".xcz") == 0 || strcasecmp(dot, ".bin") == 0 ||
           strcasecmp(dot, ".dat") == 0 || strcasecmp(dot, ".zip") == 0 ||
           strcasecmp(dot, ".tar") == 0 || strcasecmp(dot, ".ovpart") == 0;
}
constexpr Result kErrBadPath = MAKERESULT(Module_Libnx, LibnxError_BadInput);
constexpr Result kErrAccessDenied = MAKERESULT(420, 21); // haze::ResultAccessDenied -> MTP AccessDenied

static void sha256_to_hex(const u8 hash[32], char out[65]) {
    static const char kHex[] = "0123456789abcdef";
    for (int i = 0; i < 32; ++i) {
        out[i * 2]     = kHex[(hash[i] >> 4) & 0xF];
        out[i * 2 + 1] = kHex[hash[i] & 0xF];
    }
    out[64] = '\0';
}

struct Sha256StreamCache {
    char      path[FS_MAX_PATH] = "";
    Sha256Ctx ctx{};
    u64       pos = 0;
    bool      valid = false;

    void Reset() {
        path[0] = '\0';
        pos = 0;
        valid = false;
    }

    void InvalidateIf(const char *p) {
        if (valid && p && std::strcmp(path, p) == 0) Reset();
    }

    void OnWrite(const char *p, s64 off, const void *buf, u64 len) {
        if (!p || !p[0] || off < 0) return;
        if (off == 0) {
            std::snprintf(path, sizeof(path), "%s", p);
            sha256_init(&ctx);
            if (len > 0) sha256_update(&ctx, buf, static_cast<size_t>(len));
            pos = len;
            valid = true;
            return;
        }
        if (valid && std::strcmp(path, p) == 0) {
            if (static_cast<u64>(off) == pos) {
                if (len > 0) sha256_update(&ctx, buf, static_cast<size_t>(len));
                pos += len;
            } else {
                Reset();
            }
        }
    }

    Result Compute(FsFileSystem *fs, const char *safe_path, u64 max_len, u8 out_hash[32], u64 *out_hashed_size) {
        FsFile file;
        Result rc = fsFsOpenFile(fs, safe_path, FsOpenMode_Read, &file);
        if (R_FAILED(rc)) return rc;
        s64 fsize = 0;
        rc = fsFileGetSize(&file, &fsize);
        if (R_FAILED(rc)) {
            fsFileClose(&file);
            return rc;
        }
        const u64 ufs = fsize > 0 ? static_cast<u64>(fsize) : 0;
        const u64 target = (max_len > 0 && max_len < ufs) ? max_len : ufs;

        if (valid && std::strcmp(path, safe_path) == 0 && pos == target) {
            fsFileClose(&file);
            Sha256Ctx snap = ctx;
            sha256_final(&snap, out_hash);
            if (out_hashed_size) *out_hashed_size = target;
            return 0;
        }

        constexpr size_t kBufSz = 256 * 1024;
        std::unique_ptr<u8[]> buf(new (std::nothrow) u8[kBufSz]);
        if (!buf) {
            fsFileClose(&file);
            return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
        }
        Sha256Ctx c;
        sha256_init(&c);
        u64 off = 0;
        while (off < target) {
            u64 want = target - off;
            if (want > kBufSz) want = kBufSz;
            u64 got = 0;
            rc = fsFileRead(&file, static_cast<s64>(off), buf.get(), want, FsReadOption_None, &got);
            if (R_FAILED(rc)) {
                fsFileClose(&file);
                return rc;
            }
            if (got == 0) break;
            sha256_update(&c, buf.get(), static_cast<size_t>(got));
            off += got;
        }
        fsFileClose(&file);

        /* Seed rolling cache when hashing the full file so resumed writes hash in RAM. */
        if (off == ufs) {
            std::snprintf(path, sizeof(path), "%s", safe_path);
            ctx = c;
            pos = off;
            valid = true;
        }
        sha256_final(&c, out_hash);
        if (out_hashed_size) *out_hashed_size = off;
        return 0;
    }
};


static bool has_bad_rel_chars(const char *rel) {
    if (!rel) return true;
    for (const char *p = rel; *p; ++p) {
        unsigned char c = static_cast<unsigned char>(*p);
        if (c < 0x20 || c == '\\' || c == ':') return true;
    }
    // Check every '/'-delimited segment for ".."
    const char *p = rel;
    while (*p) {
        const char *slash = std::strchr(p, '/');
        size_t len = slash ? static_cast<size_t>(slash - p) : std::strlen(p);
        if (len == 2 && p[0] == '.' && p[1] == '.') return true;
        if (!slash) break;
        p = slash + 1;
    }
    return false;
}

static std::string mtp_physical_path(const char *device, const char *safe) {
    return std::string(device) + safe;
}

static bool mtp_protected(const char *device, const char *safe, const char *operation) {
    const std::string full = mtp_physical_path(device, safe);
    char reason[192];
    if (!ov_path_is_delete_protected(full.c_str(), reason, sizeof(reason))) return false;
    app_log("MTP %s blocked: %s — %s", operation, full.c_str(), reason);
    return true;
}

// Prepare an existing OunceVault NRO for an upload without deleting its directory entry.
static bool mtp_prepare_overwrite(FsFileSystem *fs, const char *device, const char *safe, Result *result) {
    const std::string full = mtp_physical_path(device, safe);
    if (!ov_path_is_mtp_updatable(full.c_str())) return false;
    FsDirEntryType type;
    if (R_FAILED(fsFsGetEntryType(fs, safe, &type)) || type != FsDirEntryType_File) return false;
    FsFile file{};
    Result rc = fsFsOpenFile(fs, safe, FsOpenMode_Write, &file);
    if (R_SUCCEEDED(rc)) {
        rc = fsFileSetSize(&file, 0);
        fsFileClose(&file);
    }
    app_log("MTP upload: overwrite %s in place (rc=0x%x)", full.c_str(), static_cast<unsigned>(rc));
    *result = rc;
    return true;
}

static bool mtp_is_staged_update(const char *device, const char *from, const char *to) {
    const std::string target = mtp_physical_path(device, to);
    if (!ov_path_is_mtp_updatable(target.c_str())) return false;
    const std::string staged = std::string(to) + ".ovpart";
    return strcasecmp(from, staged.c_str()) == 0;
}

static Result mtp_read_entire(FsFileSystem *fs, const char *path, std::vector<unsigned char> &data) {
    FsFile file{};
    Result rc = fsFsOpenFile(fs, path, FsOpenMode_Read, &file);
    if (R_FAILED(rc)) return rc;
    s64 size = 0;
    rc = fsFileGetSize(&file, &size);
    if (R_SUCCEEDED(rc) && (size < 0 || size > 128LL * 1024 * 1024)) rc = kErrBadPath;
    if (R_SUCCEEDED(rc)) {
        data.resize(static_cast<size_t>(size));
        size_t off = 0;
        while (off < data.size()) {
            u64 got = 0;
            rc = fsFileRead(&file, static_cast<s64>(off), data.data() + off, data.size() - off, 0, &got);
            if (R_FAILED(rc)) break;
            if (got == 0) { rc = kErrBadPath; break; }
            off += static_cast<size_t>(got);
        }
    }
    fsFileClose(&file);
    return rc;
}

static Result mtp_write_entire(FsFile *file, const std::vector<unsigned char> &data) {
    Result rc = fsFileSetSize(file, static_cast<s64>(data.size()));
    if (R_SUCCEEDED(rc) && !data.empty()) {
        rc = fsFileWrite(file, 0, data.data(), data.size(), 0);
    }
    return rc;
}

// The Mac companion uploads <name>.ovpart, then renames it to <name>.
// Apply that final step in place so the protected NRO never disappears.
static bool mtp_apply_staged_update(FsFileSystem *fs, const char *device, const char *from,
                                    const char *to, Result *result) {
    if (!mtp_is_staged_update(device, from, to)) return false;
    FsDirEntryType type;
    if (R_FAILED(fsFsGetEntryType(fs, to, &type))) return false;
    if (type != FsDirEntryType_File) {
        *result = kErrAccessDenied;
        return true;
    }
    const std::string full = mtp_physical_path(device, to);
    std::vector<unsigned char> incoming, previous;
    Result rc = mtp_read_entire(fs, from, incoming);
    if (R_SUCCEEDED(rc) &&
        (incoming.size() < 0x80 || std::memcmp(incoming.data() + 0x10, "NRO0", 4) != 0)) {
        rc = kErrBadPath;
    }
    if (R_SUCCEEDED(rc)) rc = mtp_read_entire(fs, to, previous);
    if (R_SUCCEEDED(rc)) {
        FsFile file{};
        rc = fsFsOpenFile(fs, to, FsOpenMode_Write, &file);
        if (R_SUCCEEDED(rc)) {
            rc = mtp_write_entire(&file, incoming);
            if (R_FAILED(rc)) {
                Result restore = mtp_write_entire(&file, previous);
                app_log("MTP upload: restore %s after failed update (rc=0x%x)", full.c_str(),
                        static_cast<unsigned>(restore));
            }
            fsFileClose(&file);
        }
    }
    if (R_SUCCEEDED(rc)) {
        Result cleanup = fsFsDeleteFile(fs, from);
        app_log("MTP upload: updated %s from staged upload (cleanup rc=0x%x)", full.c_str(),
                static_cast<unsigned>(cleanup));
    } else {
        app_log("MTP upload: failed to update %s from staged upload (rc=0x%x)", full.c_str(),
                static_cast<unsigned>(rc));
    }
    *result = rc;
    return true;
}

struct MtpTurboHooks {
    void (*on_begin)(const char *storage_display, const char *base_dir) = nullptr;
    void (*on_progress)(uint32_t files_done, uint32_t total_files,
                        uint64_t bytes_done, uint64_t total_bytes,
                        uint64_t chunk_bytes, const char *cur_relpath) = nullptr;
    void (*on_end)(bool ok, uint32_t files_done, uint64_t bytes_done, const char *err_msg) = nullptr;
};

static MtpTurboHooks g_turbo_hooks{};

struct MtpTurboSession {
    OvTurboUnpack unpack{};
    bool          active = false;
    bool          failed = false;
    uint64_t      expected_offset = 0;

    ~MtpTurboSession() {
        if (active) {
            ov_turbo_finish(&unpack);
            active = false;
        }
    }

    static std::string ParentBaseDir(const char *device, const char *safe) {
        const char *slash = safe ? std::strrchr(safe, '/') : nullptr;
        if (!slash || slash == safe) {
            return std::string(device) + "/";
        }
        return std::string(device) + std::string(safe, static_cast<size_t>(slash - safe));
    }

    Result OnCreate() {
        if (active) {
            ov_turbo_finish(&unpack);
            active = false;
        }
        failed = false;
        expected_offset = 0;
        return 0;
    }

    Result OnOpen(const char *device, const char *storage_display, const char *safe, u32 mode, FsFile *out_file) {
        if ((mode & FsOpenMode_Write) == 0) return kErrBadPath;
        if (active) {
            ov_turbo_finish(&unpack);
            active = false;
        }
        const std::string base_dir = ParentBaseDir(device, safe);
        if (!ov_turbo_init(&unpack, base_dir.c_str())) return kErrBadPath;
        active = true;
        failed = false;
        expected_offset = 0;
        if (out_file) std::memset(out_file, 0, sizeof(*out_file));
        if (g_turbo_hooks.on_begin) g_turbo_hooks.on_begin(storage_display, base_dir.c_str());
        return 0;
    }

    Result OnWrite(s64 off, const void *buf, u64 write_size) {
        if (failed) return unpack.blocked_protected ? kErrAccessDenied : kErrBadPath;
        if (off < 0 || static_cast<uint64_t>(off) != expected_offset) {
            failed = true;
            std::snprintf(unpack.error_msg, sizeof(unpack.error_msg),
                          "non-sequential Turbo write offset");
            app_log("Turbo Folder: non-sequential offset %lld (expected %llu)",
                    static_cast<long long>(off),
                    static_cast<unsigned long long>(expected_offset));
            return kErrBadPath;
        }
        if (!ov_turbo_feed(&unpack, static_cast<const uint8_t *>(buf), static_cast<size_t>(write_size))) {
            failed = true;
            app_log("Turbo Folder error: %s", unpack.error_msg);
            return unpack.blocked_protected ? kErrAccessDenied : kErrBadPath;
        }
        expected_offset += write_size;
        if (g_turbo_hooks.on_progress) {
            g_turbo_hooks.on_progress(unpack.files_done, unpack.total_files,
                                      unpack.bytes_done, unpack.total_payload_bytes,
                                      write_size, unpack.current_relpath);
        }
        return 0;
    }

    void OnClose(FsFileSystem *fs) {
        const bool fin_ok = ov_turbo_finish(&unpack);
        const bool ok = (!failed) && fin_ok;
        active = false;
        if (fs) fsFsCommit(fs);
        if (ok) {
            ov_keyscan_notify_tree();
            app_log("Turbo Folder: unpacked %u files (%u dirs, %.2f MB) into %s",
                    unpack.files_done, unpack.dirs_done,
                    static_cast<double>(unpack.bytes_done) / (1024.0 * 1024.0),
                    unpack.base_dir);
        } else {
            app_log("Turbo Folder failed: %s", unpack.error_msg[0] ? unpack.error_msg : "unpack failed");
        }
        if (g_turbo_hooks.on_end) {
            g_turbo_hooks.on_end(ok, unpack.files_done, unpack.bytes_done, unpack.error_msg);
        }
    }

    void OnDelete() {
        if (active) {
            ov_turbo_finish(&unpack);
            active = false;
            if (g_turbo_hooks.on_end) {
                g_turbo_hooks.on_end(false, unpack.files_done, unpack.bytes_done, "cancelled");
            }
        }
    }
};

// =========================================================================
// Storage 1: "1: Project Spider (NAND)" — STRICTLY sandboxed to /project_spider
// Physically impossible for MTP host to access /Contents, /save, /Album, etc.
// =========================================================================
class FsProjectSpider final : public haze::FileSystemProxyImpl {
public:
    explicit FsProjectSpider(FsFileSystem *user_fs) : m_fs(user_fs) {}

    ~FsProjectSpider() {
        if (m_fs) fsFsCommit(m_fs);
    }

    const char *GetName() const override { return "spider:"; }
    const char *GetDisplayName() const override { return "1: Project Spider (NAND)"; }

    Result GetTotalSpace(const char *path, s64 *out) override {
        (void)path;
        return fsFsGetTotalSpace(m_fs, "/", out);
    }

    Result GetFreeSpace(const char *path, s64 *out) override {
        (void)path;
        return fsFsGetFreeSpace(m_fs, "/", out);
    }

    Result CheckProtectedMutation(const char *path, const char *operation) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe))) return 0; // Existing operation reports the bad path.
        if (mtp_protected("user:", safe, operation)) return kErrAccessDenied;
        return 0;
    }

    Result GetEntryType(const char *path, FsDirEntryType *out_entry_type) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe))) return kErrBadPath;
        if (ov_turbo_is_protocol_filename(safe)) {
            if (out_entry_type) *out_entry_type = FsDirEntryType_File;
            return 0;
        }
        return fsFsGetEntryType(m_fs, safe, out_entry_type);
    }

    Result CreateFile(const char *path, s64 size, u32 option) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || IsRoot(safe)) return kErrBadPath;
        if (ov_turbo_is_protocol_filename(safe)) return m_turbo.OnCreate();
        { Result update_rc = 0;
          if (mtp_prepare_overwrite(m_fs, "user:", safe, &update_rc)) return update_rc; }
        const bool want_big = (size >= kBigFileThreshold) || ((option & FsCreateOption_BigFile) != 0) || is_potential_big_file_ext(safe);
        if (want_big) {
            Result rc = fsFsCreateFile(m_fs, safe, 0, option | FsCreateOption_BigFile);
            if (R_SUCCEEDED(rc)) return rc;
            if (size >= kBigFileThreshold || (option & FsCreateOption_BigFile)) return rc;
        }
        return fsFsCreateFile(m_fs, safe, size, option);
    }

    Result DeleteFile(const char *path) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || IsRoot(safe)) return kErrBadPath;
        if (ov_turbo_is_protocol_filename(safe)) { m_turbo.OnDelete(); return 0; }
        if (mtp_protected("user:", safe, "DeleteObject")) return kErrAccessDenied;
        m_sha_cache.InvalidateIf(safe);
        {
            Result key_rc = fsFsDeleteFile(m_fs, safe);
            if (R_SUCCEEDED(key_rc)) ov_keyscan_notify(safe);
            return key_rc;
        }
    }

    Result RenameFile(const char *old_path, const char *new_path) override {
        char safe_old[FS_MAX_PATH], safe_new[FS_MAX_PATH];
        if (!MakeSafePath(old_path, safe_old, sizeof(safe_old)) || IsRoot(safe_old)) return kErrBadPath;
        if (!MakeSafePath(new_path, safe_new, sizeof(safe_new)) || IsRoot(safe_new)) return kErrBadPath;
        if (mtp_protected("user:", safe_old, "MoveObject/Rename")) return kErrAccessDenied;
        { Result staged_rc = 0;
          if (mtp_apply_staged_update(m_fs, "user:", safe_old, safe_new, &staged_rc)) {
              m_sha_cache.InvalidateIf(safe_old);
              m_sha_cache.InvalidateIf(safe_new);
              return staged_rc;
          } }
        m_sha_cache.InvalidateIf(safe_old);
        m_sha_cache.InvalidateIf(safe_new);
        {
            Result key_rc = fsFsRenameFile(m_fs, safe_old, safe_new);
            if (R_SUCCEEDED(key_rc)) {
                ov_keyscan_notify(safe_old);
                ov_keyscan_notify(safe_new);
            }
            return key_rc;
        }
    }

    Result OpenFile(const char *path, u32 mode, FsFile *out_file) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || IsRoot(safe)) return kErrBadPath;
        if (ov_turbo_is_protocol_filename(safe)) {
            m_write_path[0] = '\0';
            return m_turbo.OnOpen("user:", GetDisplayName(), safe, mode, out_file);
        }
        Result rc = fsFsOpenFile(m_fs, safe, mode, out_file);
        if (R_SUCCEEDED(rc) && (mode & FsOpenMode_Write)) {
            std::snprintf(m_write_path, sizeof(m_write_path), "%s", safe);
        }
        return rc;
    }

    Result GetFileSize(FsFile *file, s64 *out_size) override {
        if (m_turbo.active) { if (out_size) *out_size = 0; return 0; }
        return fsFileGetSize(file, out_size);
    }

    Result SetFileSize(FsFile *file, s64 size) override {
        if (m_turbo.active) return 0;
        if (m_write_path[0]) m_sha_cache.InvalidateIf(m_write_path);
        return fsFileSetSize(file, size);
    }

    Result ReadFile(FsFile *file, s64 off, void *buf, u64 read_size, u32 option, u64 *out_bytes_read) override {
        return fsFileRead(file, off, buf, read_size, option, out_bytes_read);
    }

    Result WriteFile(FsFile *file, s64 off, const void *buf, u64 write_size, u32 option) override {
        if (m_turbo.active) return m_turbo.OnWrite(off, buf, write_size);
        Result rc = fsFileWrite(file, off, buf, write_size, option);
        if (R_SUCCEEDED(rc) && m_write_path[0]) {
            m_sha_cache.OnWrite(m_write_path, off, buf, write_size);
        }
        return rc;
    }

    void CloseFile(FsFile *file) override {
        if (m_turbo.active) { m_turbo.OnClose(m_fs); return; }
        fsFileClose(file);
        if (m_write_path[0]) ov_keyscan_notify(m_write_path);
        m_write_path[0] = '\0';
    }

    Result GetFileSha256(const char *path, u64 max_len, u8 out_hash[32], u64 *out_hashed_size) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || IsRoot(safe)) return kErrBadPath;
        return m_sha_cache.Compute(m_fs, safe, max_len, out_hash, out_hashed_size);
    }

    Result CreateDirectory(const char *path) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || IsRoot(safe)) return kErrBadPath;
        return fsFsCreateDirectory(m_fs, safe);
    }

    Result DeleteDirectoryRecursively(const char *path) override {
        char safe[FS_MAX_PATH];
        // NEVER allow deleting /project_spider root itself!
        if (!MakeSafePath(path, safe, sizeof(safe)) || IsRoot(safe)) return kErrBadPath;
        if (mtp_protected("user:", safe, "DeleteObject (folder)")) return kErrAccessDenied;
        {
            Result key_rc = fsFsDeleteDirectoryRecursively(m_fs, safe);
            if (R_SUCCEEDED(key_rc)) ov_keyscan_notify_tree();
            return key_rc;
        }
    }

    Result RenameDirectory(const char *old_path, const char *new_path) override {
        char safe_old[FS_MAX_PATH], safe_new[FS_MAX_PATH];
        if (!MakeSafePath(old_path, safe_old, sizeof(safe_old)) || IsRoot(safe_old)) return kErrBadPath;
        if (!MakeSafePath(new_path, safe_new, sizeof(safe_new)) || IsRoot(safe_new)) return kErrBadPath;
        if (mtp_protected("user:", safe_old, "MoveObject/Rename (folder)")) return kErrAccessDenied;
        {
            Result key_rc = fsFsRenameDirectory(m_fs, safe_old, safe_new);
            if (R_SUCCEEDED(key_rc)) ov_keyscan_notify_tree();
            return key_rc;
        }
    }

    Result OpenDirectory(const char *path, u32 mode, FsDir *out_dir) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe))) return kErrBadPath;
        return fsFsOpenDirectory(m_fs, safe, mode, out_dir);
    }

    Result ReadDirectory(FsDir *d, s64 *out_total_entries, size_t max_entries, FsDirectoryEntry *buf) override {
        return fsDirRead(d, out_total_entries, max_entries, buf);
    }

    Result GetDirectoryEntryCount(FsDir *d, s64 *out_count) override {
        return fsDirGetEntryCount(d, out_count);
    }

    void CloseDirectory(FsDir *d) override {
        fsDirClose(d);
    }

private:
    FsFileSystem *m_fs;
    Sha256StreamCache m_sha_cache;
    MtpTurboSession   m_turbo{};
    char m_write_path[FS_MAX_PATH] = "";

    static bool IsRoot(const char *safe) {
        return std::strcmp(safe, "/project_spider") == 0;
    }

    bool MakeSafePath(const char *in, char *out, size_t out_sz) const {
        if (!in || !out || out_sz == 0) return false;
        const char *p = in;
        if (*p == '/') ++p;
        const char *name = GetName();
        size_t nlen = std::strlen(name);
        if (nlen > 0 && strncasecmp(p, name, nlen) == 0) {
            p += nlen;
        }
        while (*p == '/') ++p;

        if (has_bad_rel_chars(p)) return false;

        int n = 0;
        if (*p == '\0') {
            n = std::snprintf(out, out_sz, "/project_spider");
        } else {
            n = std::snprintf(out, out_sz, "/project_spider/%s", p);
        }
        if (n <= 0 || static_cast<size_t>(n) >= out_sz) return false;
        // Strip trailing slash (except root)
        size_t len = std::strlen(out);
        while (len > 1 && out[len - 1] == '/') out[--len] = '\0';
        return (std::strcmp(out, "/project_spider") == 0 ||
                std::strncmp(out, "/project_spider/", 16) == 0);
    }
};

// =========================================================================
// Storage 2: "2: SD Card" — rooted at sdmc:/
// =========================================================================
class FsSdCard final : public haze::FileSystemProxyImpl {
public:
    explicit FsSdCard(FsFileSystem *sd_fs) : m_fs(sd_fs) {}

    ~FsSdCard() {
        if (m_fs) fsFsCommit(m_fs);
    }

    const char *GetName() const override { return "sdmc:"; }
    const char *GetDisplayName() const override { return "2: SD Card"; }

    Result GetTotalSpace(const char *path, s64 *out) override {
        (void)path;
        return fsFsGetTotalSpace(m_fs, "/", out);
    }

    Result GetFreeSpace(const char *path, s64 *out) override {
        (void)path;
        return fsFsGetFreeSpace(m_fs, "/", out);
    }

    Result CheckProtectedMutation(const char *path, const char *operation) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe))) return 0; // Existing operation reports the bad path.
        if (mtp_protected("sdmc:", safe, operation)) return kErrAccessDenied;
        return 0;
    }

    Result GetEntryType(const char *path, FsDirEntryType *out_entry_type) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe))) return kErrBadPath;
        if (ov_turbo_is_protocol_filename(safe)) {
            if (out_entry_type) *out_entry_type = FsDirEntryType_File;
            return 0;
        }
        return fsFsGetEntryType(m_fs, safe, out_entry_type);
    }

    Result CreateFile(const char *path, s64 size, u32 option) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || std::strcmp(safe, "/") == 0) return kErrBadPath;
        if (ov_turbo_is_protocol_filename(safe)) return m_turbo.OnCreate();
        m_sha_cache.InvalidateIf(safe);
        { Result update_rc = 0;
          if (mtp_prepare_overwrite(m_fs, "sdmc:", safe, &update_rc)) return update_rc; }
        const bool want_big = (size >= kBigFileThreshold) || ((option & FsCreateOption_BigFile) != 0) || is_potential_big_file_ext(safe);
        if (want_big) {
            Result rc = fsFsCreateFile(m_fs, safe, 0, option | FsCreateOption_BigFile);
            if (R_SUCCEEDED(rc)) return rc;
            if (size >= kBigFileThreshold || (option & FsCreateOption_BigFile)) return rc;
        }
        return fsFsCreateFile(m_fs, safe, size, option);
    }

    Result DeleteFile(const char *path) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || std::strcmp(safe, "/") == 0) return kErrBadPath;
        if (ov_turbo_is_protocol_filename(safe)) { m_turbo.OnDelete(); return 0; }
        if (mtp_protected("sdmc:", safe, "DeleteObject")) return kErrAccessDenied;
        m_sha_cache.InvalidateIf(safe);
        {
            Result key_rc = fsFsDeleteFile(m_fs, safe);
            if (R_SUCCEEDED(key_rc)) ov_keyscan_notify(safe);
            return key_rc;
        }
    }

    Result RenameFile(const char *old_path, const char *new_path) override {
        char safe_old[FS_MAX_PATH], safe_new[FS_MAX_PATH];
        if (!MakeSafePath(old_path, safe_old, sizeof(safe_old))) return kErrBadPath;
        if (!MakeSafePath(new_path, safe_new, sizeof(safe_new))) return kErrBadPath;
        if (mtp_protected("sdmc:", safe_old, "MoveObject/Rename")) return kErrAccessDenied;
        { Result staged_rc = 0;
          if (mtp_apply_staged_update(m_fs, "sdmc:", safe_old, safe_new, &staged_rc)) {
              m_sha_cache.InvalidateIf(safe_old);
              m_sha_cache.InvalidateIf(safe_new);
              return staged_rc;
          } }
        m_sha_cache.InvalidateIf(safe_old);
        m_sha_cache.InvalidateIf(safe_new);
        {
            Result key_rc = fsFsRenameFile(m_fs, safe_old, safe_new);
            if (R_SUCCEEDED(key_rc)) {
                ov_keyscan_notify(safe_old);
                ov_keyscan_notify(safe_new);
            }
            return key_rc;
        }
    }

    Result OpenFile(const char *path, u32 mode, FsFile *out_file) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe))) return kErrBadPath;
        if (ov_turbo_is_protocol_filename(safe)) {
            m_write_path[0] = '\0';
            return m_turbo.OnOpen("sdmc:", GetDisplayName(), safe, mode, out_file);
        }
        Result rc = fsFsOpenFile(m_fs, safe, mode, out_file);
        if (R_SUCCEEDED(rc) && (mode & FsOpenMode_Write)) {
            std::snprintf(m_write_path, sizeof(m_write_path), "%s", safe);
        }
        return rc;
    }

    Result GetFileSize(FsFile *file, s64 *out_size) override {
        if (m_turbo.active) { if (out_size) *out_size = 0; return 0; }
        return fsFileGetSize(file, out_size);
    }

    Result SetFileSize(FsFile *file, s64 size) override {
        if (m_turbo.active) return 0;
        if (m_write_path[0]) m_sha_cache.InvalidateIf(m_write_path);
        return fsFileSetSize(file, size);
    }

    Result ReadFile(FsFile *file, s64 off, void *buf, u64 read_size, u32 option, u64 *out_bytes_read) override {
        return fsFileRead(file, off, buf, read_size, option, out_bytes_read);
    }

    Result WriteFile(FsFile *file, s64 off, const void *buf, u64 write_size, u32 option) override {
        if (m_turbo.active) return m_turbo.OnWrite(off, buf, write_size);
        Result rc = fsFileWrite(file, off, buf, write_size, option);
        if (R_SUCCEEDED(rc) && m_write_path[0]) {
            m_sha_cache.OnWrite(m_write_path, off, buf, write_size);
        }
        return rc;
    }

    void CloseFile(FsFile *file) override {
        if (m_turbo.active) { m_turbo.OnClose(m_fs); return; }
        fsFileClose(file);
        if (m_write_path[0]) ov_keyscan_notify(m_write_path);
        m_write_path[0] = '\0';
    }

    Result GetFileSha256(const char *path, u64 max_len, u8 out_hash[32], u64 *out_hashed_size) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || std::strcmp(safe, "/") == 0) return kErrBadPath;
        return m_sha_cache.Compute(m_fs, safe, max_len, out_hash, out_hashed_size);
    }

    Result CreateDirectory(const char *path) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || std::strcmp(safe, "/") == 0) return kErrBadPath;
        return fsFsCreateDirectory(m_fs, safe);
    }

    Result DeleteDirectoryRecursively(const char *path) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || std::strcmp(safe, "/") == 0) return kErrBadPath;
        if (mtp_protected("sdmc:", safe, "DeleteObject (folder)")) return kErrAccessDenied;
        {
            Result key_rc = fsFsDeleteDirectoryRecursively(m_fs, safe);
            if (R_SUCCEEDED(key_rc)) ov_keyscan_notify_tree();
            return key_rc;
        }
    }

    Result RenameDirectory(const char *old_path, const char *new_path) override {
        char safe_old[FS_MAX_PATH], safe_new[FS_MAX_PATH];
        if (!MakeSafePath(old_path, safe_old, sizeof(safe_old))) return kErrBadPath;
        if (!MakeSafePath(new_path, safe_new, sizeof(safe_new))) return kErrBadPath;
        if (mtp_protected("sdmc:", safe_old, "MoveObject/Rename (folder)")) return kErrAccessDenied;
        {
            Result key_rc = fsFsRenameDirectory(m_fs, safe_old, safe_new);
            if (R_SUCCEEDED(key_rc)) ov_keyscan_notify_tree();
            return key_rc;
        }
    }

    Result OpenDirectory(const char *path, u32 mode, FsDir *out_dir) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe))) return kErrBadPath;
        return fsFsOpenDirectory(m_fs, safe, mode, out_dir);
    }

    Result ReadDirectory(FsDir *d, s64 *out_total_entries, size_t max_entries, FsDirectoryEntry *buf) override {
        return fsDirRead(d, out_total_entries, max_entries, buf);
    }

    Result GetDirectoryEntryCount(FsDir *d, s64 *out_count) override {
        return fsDirGetEntryCount(d, out_count);
    }

    void CloseDirectory(FsDir *d) override {
        fsDirClose(d);
    }

private:
    FsFileSystem *m_fs;
    Sha256StreamCache m_sha_cache;
    MtpTurboSession   m_turbo{};
    char m_write_path[FS_MAX_PATH] = "";

    bool MakeSafePath(const char *in, char *out, size_t out_sz) const {
        if (!in || !out || out_sz == 0) return false;
        const char *p = in;
        if (*p == '/') ++p;
        const char *name = GetName();
        size_t nlen = std::strlen(name);
        if (nlen > 0 && strncasecmp(p, name, nlen) == 0) {
            p += nlen;
        }
        while (*p == '/') ++p;
        if (has_bad_rel_chars(p)) return false;

        int n = (*p == '\0')
            ? std::snprintf(out, out_sz, "/")
            : std::snprintf(out, out_sz, "/%s", p);
        if (n <= 0 || static_cast<size_t>(n) >= out_sz) return false;
        size_t len = std::strlen(out);
        while (len > 1 && out[len - 1] == '/') out[--len] = '\0';
        return true;
    }
};


// =========================================================================
// Storage 5: "5: Root USER NAND (user:/)" — opt-in full USER partition root.
// Backed by the already-mounted FsBisPartitionId_User device (user:/).
// NEVER opens FsBisPartitionId_System. Exposed only after the USB toggle.
// =========================================================================
class FsRootUserNand final : public haze::FileSystemProxyImpl {
public:
    explicit FsRootUserNand(FsFileSystem *user_fs) : m_fs(user_fs) {}

    ~FsRootUserNand() {
        if (m_fs) fsFsCommit(m_fs);
    }

    const char *GetName() const override { return "user:"; }
    const char *GetDisplayName() const override { return "5: Root USER NAND (user:/)"; }

    Result GetTotalSpace(const char *path, s64 *out) override {
        (void)path;
        return fsFsGetTotalSpace(m_fs, "/", out);
    }

    Result GetFreeSpace(const char *path, s64 *out) override {
        (void)path;
        return fsFsGetFreeSpace(m_fs, "/", out);
    }

    Result CheckProtectedMutation(const char *path, const char *operation) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe))) return 0; // Existing operation reports the bad path.
        if (mtp_protected("user:", safe, operation)) return kErrAccessDenied;
        return 0;
    }

    Result GetEntryType(const char *path, FsDirEntryType *out_entry_type) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe))) return kErrBadPath;
        if (ov_turbo_is_protocol_filename(safe)) {
            if (out_entry_type) *out_entry_type = FsDirEntryType_File;
            return 0;
        }
        return fsFsGetEntryType(m_fs, safe, out_entry_type);
    }

    Result CreateFile(const char *path, s64 size, u32 option) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || std::strcmp(safe, "/") == 0) return kErrBadPath;
        if (ov_turbo_is_protocol_filename(safe)) return m_turbo.OnCreate();
        m_sha_cache.InvalidateIf(safe);
        { Result update_rc = 0;
          if (mtp_prepare_overwrite(m_fs, "user:", safe, &update_rc)) return update_rc; }
        const bool want_big = (size >= kBigFileThreshold) || ((option & FsCreateOption_BigFile) != 0) || is_potential_big_file_ext(safe);
        if (want_big) {
            Result rc = fsFsCreateFile(m_fs, safe, 0, option | FsCreateOption_BigFile);
            if (R_SUCCEEDED(rc)) return rc;
            if (size >= kBigFileThreshold || (option & FsCreateOption_BigFile)) return rc;
        }
        return fsFsCreateFile(m_fs, safe, size, option);
    }

    Result DeleteFile(const char *path) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || std::strcmp(safe, "/") == 0) return kErrBadPath;
        if (ov_turbo_is_protocol_filename(safe)) { m_turbo.OnDelete(); return 0; }
        if (mtp_protected("user:", safe, "DeleteObject")) return kErrAccessDenied;
        m_sha_cache.InvalidateIf(safe);
        {
            Result key_rc = fsFsDeleteFile(m_fs, safe);
            if (R_SUCCEEDED(key_rc)) ov_keyscan_notify(safe);
            return key_rc;
        }
    }

    Result RenameFile(const char *old_path, const char *new_path) override {
        char safe_old[FS_MAX_PATH], safe_new[FS_MAX_PATH];
        if (!MakeSafePath(old_path, safe_old, sizeof(safe_old))) return kErrBadPath;
        if (!MakeSafePath(new_path, safe_new, sizeof(safe_new))) return kErrBadPath;
        if (mtp_protected("user:", safe_old, "MoveObject/Rename")) return kErrAccessDenied;
        { Result staged_rc = 0;
          if (mtp_apply_staged_update(m_fs, "user:", safe_old, safe_new, &staged_rc)) {
              m_sha_cache.InvalidateIf(safe_old);
              m_sha_cache.InvalidateIf(safe_new);
              return staged_rc;
          } }
        m_sha_cache.InvalidateIf(safe_old);
        m_sha_cache.InvalidateIf(safe_new);
        {
            Result key_rc = fsFsRenameFile(m_fs, safe_old, safe_new);
            if (R_SUCCEEDED(key_rc)) {
                ov_keyscan_notify(safe_old);
                ov_keyscan_notify(safe_new);
            }
            return key_rc;
        }
    }

    Result OpenFile(const char *path, u32 mode, FsFile *out_file) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe))) return kErrBadPath;
        if (ov_turbo_is_protocol_filename(safe)) {
            m_write_path[0] = '\0';
            return m_turbo.OnOpen("user:", GetDisplayName(), safe, mode, out_file);
        }
        Result rc = fsFsOpenFile(m_fs, safe, mode, out_file);
        if (R_SUCCEEDED(rc) && (mode & FsOpenMode_Write)) {
            std::snprintf(m_write_path, sizeof(m_write_path), "%s", safe);
        }
        return rc;
    }

    Result GetFileSize(FsFile *file, s64 *out_size) override {
        if (m_turbo.active) { if (out_size) *out_size = 0; return 0; }
        return fsFileGetSize(file, out_size);
    }

    Result SetFileSize(FsFile *file, s64 size) override {
        if (m_turbo.active) return 0;
        if (m_write_path[0]) m_sha_cache.InvalidateIf(m_write_path);
        return fsFileSetSize(file, size);
    }

    Result ReadFile(FsFile *file, s64 off, void *buf, u64 read_size, u32 option, u64 *out_bytes_read) override {
        return fsFileRead(file, off, buf, read_size, option, out_bytes_read);
    }

    Result WriteFile(FsFile *file, s64 off, const void *buf, u64 write_size, u32 option) override {
        if (m_turbo.active) return m_turbo.OnWrite(off, buf, write_size);
        Result rc = fsFileWrite(file, off, buf, write_size, option);
        if (R_SUCCEEDED(rc) && m_write_path[0]) {
            m_sha_cache.OnWrite(m_write_path, off, buf, write_size);
        }
        return rc;
    }

    void CloseFile(FsFile *file) override {
        if (m_turbo.active) { m_turbo.OnClose(m_fs); return; }
        fsFileClose(file);
        if (m_write_path[0]) ov_keyscan_notify(m_write_path);
        m_write_path[0] = '\0';
    }

    Result GetFileSha256(const char *path, u64 max_len, u8 out_hash[32], u64 *out_hashed_size) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || std::strcmp(safe, "/") == 0) return kErrBadPath;
        return m_sha_cache.Compute(m_fs, safe, max_len, out_hash, out_hashed_size);
    }

    Result CreateDirectory(const char *path) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || std::strcmp(safe, "/") == 0) return kErrBadPath;
        return fsFsCreateDirectory(m_fs, safe);
    }

    Result DeleteDirectoryRecursively(const char *path) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || std::strcmp(safe, "/") == 0) return kErrBadPath;
        if (mtp_protected("user:", safe, "DeleteObject (folder)")) return kErrAccessDenied;
        {
            Result key_rc = fsFsDeleteDirectoryRecursively(m_fs, safe);
            if (R_SUCCEEDED(key_rc)) ov_keyscan_notify_tree();
            return key_rc;
        }
    }

    Result RenameDirectory(const char *old_path, const char *new_path) override {
        char safe_old[FS_MAX_PATH], safe_new[FS_MAX_PATH];
        if (!MakeSafePath(old_path, safe_old, sizeof(safe_old))) return kErrBadPath;
        if (!MakeSafePath(new_path, safe_new, sizeof(safe_new))) return kErrBadPath;
        if (mtp_protected("user:", safe_old, "MoveObject/Rename (folder)")) return kErrAccessDenied;
        {
            Result key_rc = fsFsRenameDirectory(m_fs, safe_old, safe_new);
            if (R_SUCCEEDED(key_rc)) ov_keyscan_notify_tree();
            return key_rc;
        }
    }

    Result OpenDirectory(const char *path, u32 mode, FsDir *out_dir) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe))) return kErrBadPath;
        return fsFsOpenDirectory(m_fs, safe, mode, out_dir);
    }

    Result ReadDirectory(FsDir *d, s64 *out_total_entries, size_t max_entries, FsDirectoryEntry *buf) override {
        return fsDirRead(d, out_total_entries, max_entries, buf);
    }

    Result GetDirectoryEntryCount(FsDir *d, s64 *out_count) override {
        return fsDirGetEntryCount(d, out_count);
    }

    void CloseDirectory(FsDir *d) override {
        fsDirClose(d);
    }

private:
    FsFileSystem *m_fs;
    Sha256StreamCache m_sha_cache;
    MtpTurboSession   m_turbo{};
    char m_write_path[FS_MAX_PATH] = "";

    bool MakeSafePath(const char *in, char *out, size_t out_sz) const {
        return ov_root_user_nand_safe_path(in, out, out_sz);
    }
};


// =========================================================================
// Storage 3: "3: Direct NUP Install (NAND)" — Virtual USB-C -> NAND HOME Sink
// Storage 4: "4: Direct NUP Install (SD Card)" — Virtual USB-C -> SD Card HOME Sink
//   (exposed whenever the SD card is mounted; if the card cannot hold HOME titles,
//   e.g. a non-Express microSD, the install fails with a clear message)
// Streams incoming .nup bytes directly into SeedSwap NupStream + HomePrebuild.
// The game data is not staged on SD or NAND; only a bounded temporary spill cache
// (at most NUP_STREAM_SPILL_MAX) of earlier bytes is kept for backward reads.
// =========================================================================
struct MtpStreamJob {
    NupStream stream;
    bool      to_sd;
    Thread    worker;
    bool      worker_started;
    bool      worker_done;
    bool      ok;
    char      filename[160];
    char      result_msg[320];
};

static bool mtp_stream_prog_cb(void *ctx, float frac, const char *stage);
static void mtp_stream_mark_active(bool active, uint64_t known_size);
static void mtp_stream_mark_finalizing(void);
static void mtp_stream_set_known_size(uint64_t size);
Mutex g_stream_done_mutex;

static void mtp_stream_worker(void *arg) {
    MtpStreamJob *job = static_cast<MtpStreamJob *>(arg);
    if (!job) return;
    job->ok = ov_nup_install_stream_to_home_target(&job->stream, job->to_sd, mtp_stream_prog_cb, job,
                                            job->result_msg, sizeof(job->result_msg));
    mutexLock(&g_stream_done_mutex);
    job->worker_done = true;
    mutexUnlock(&g_stream_done_mutex);
}

static bool mtp_stream_worker_done(MtpStreamJob *job) {
    mutexLock(&g_stream_done_mutex);
    bool done = job->worker_done;
    mutexUnlock(&g_stream_done_mutex);
    return done;
}

static void mtp_stream_mark_paused(uint64_t rx, uint64_t total, const char *name);

class FsNupStream final : public haze::FileSystemProxyImpl {
public:
    static constexpr const char *kResumeJsonName = ".ov_resume.json";
    static constexpr const char *kTrailerBinName = ".ov_nup_trailer.bin";
    static constexpr const char *kProbeBinName   = ".ov_stream_probe.bin";
    static constexpr size_t      kProbeMaxWire   = 8u * 1024u * 1024u;
    static constexpr size_t kTrailerMaxWireBytes = NUP_STREAM_PRELOAD_MAX_BYTES + 8192u;

    explicit FsNupStream(bool to_sd = false) : m_to_sd(to_sd) {}
#ifdef OV_MTP_HOST_TEST
    friend int ::ov_mtp_host_chunk_test();
#endif
    ~FsNupStream() { AbortActive(); }

    const char *GetName() const override { return m_to_sd ? "streamsd:" : "stream:"; }
    const char *GetDisplayName() const override {
        return m_to_sd ? "4: Direct Game Install (SD Card)" : "3: Direct Game Install (NAND)";
    }
    bool MultiThreadTransfer(s64, bool) override { return false; }

    Result GetTotalSpace(const char *, s64 *out) override {
        uint64_t fb = 0;
        if (ov_nup_home_free_for(m_to_sd, &fb)) { *out = static_cast<s64>(fb); return 0; }
        *out = m_to_sd ? 0 : (64LL << 30);
        return 0;
    }

    Result GetFreeSpace(const char *, s64 *out) override {
        uint64_t fb = 0;
        if (ov_nup_home_free_for(m_to_sd, &fb)) { *out = static_cast<s64>(fb); return 0; }
        *out = m_to_sd ? 0 : (64LL << 30);
        return 0;
    }

    Result GetEntryType(const char *path, FsDirEntryType *out_entry_type) override {
        char rel[256];
        if (!ExtractRel(path, rel, sizeof(rel))) return kErrBadPath;
        if (rel[0] == '\0') {
            *out_entry_type = FsDirEntryType_Dir;
            return 0;
        }
        if (m_job && m_paused && strcasecmp(rel, kResumeJsonName) == 0) {
            *out_entry_type = FsDirEntryType_File;
            return 0;
        }
        if (strcasecmp(rel, kTrailerBinName) == 0 &&
            (m_writing_trailer || !m_trailer_wire.empty() || !m_pending_trailer.empty())) {
            *out_entry_type = FsDirEntryType_File;
            return 0;
        }
        if (strcasecmp(rel, kProbeBinName) == 0 &&
            (m_writing_probe || m_reading_probe || !m_probe_rsp.empty())) {
            *out_entry_type = FsDirEntryType_File;
            return 0;
        }
        if ((m_pending_name[0] && strcasecmp(rel, m_pending_name) == 0) ||
            (m_job && strcasecmp(rel, m_job->filename) == 0) ||
            (m_last_valid && strcasecmp(rel, m_last_name) == 0)) {
            *out_entry_type = FsDirEntryType_File;
            return 0;
        }
        return MAKERESULT(Module_Libnx, LibnxError_NotFound);
    }

    Result CreateFile(const char *path, s64 size, u32) override {
        char rel[256];
        if (!ExtractRel(path, rel, sizeof(rel)) || rel[0] == '\0') return kErrBadPath;
        if (strcasecmp(rel, kTrailerBinName) == 0) {
            m_trailer_wire.clear();
            m_pending_trailer.clear();
            m_pending_trailer_nup_size = 0;
            return 0;
        }
        if (strcasecmp(rel, kProbeBinName) == 0) {
            m_probe_req.clear();
            m_probe_rsp.clear();
            return 0;
        }
        const char *dot = std::strrchr(rel, '.');
#ifdef OV_SWITCH1
        if (!dot || (strcasecmp(dot, ".nsp") != 0 &&
                     strcasecmp(dot, ".nsz") != 0 && strcasecmp(dot, ".xci") != 0 &&
                     strcasecmp(dot, ".xcz") != 0)) return kErrBadPath;
#else
        if (!dot || (strcasecmp(dot, ".nup") != 0 && strcasecmp(dot, ".nsp") != 0 &&
                     strcasecmp(dot, ".nsz") != 0 && strcasecmp(dot, ".xci") != 0 &&
                     strcasecmp(dot, ".xcz") != 0)) return kErrBadPath;
#endif
        if (m_job) {
            if (m_paused && strcasecmp(rel, m_job->filename) == 0 && !nup_stream_failed(&m_job->stream)) {
                std::snprintf(m_pending_name, sizeof(m_pending_name), "%.159s", rel);
                if (size > 0) m_pending_size = static_cast<uint64_t>(size);
                return 0;
            }
            if (m_paused) {
                AbortActive();
            } else {
                return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
            }
        }
        std::snprintf(m_pending_name, sizeof(m_pending_name), "%.159s", rel);
        m_pending_size = size > 0 ? static_cast<uint64_t>(size) : 0;
        return 0;
    }

    void SetIncomingObjectSize(const char *path, s64 size) override {
        if (size <= 0) return;
        char rel[256];
        if (path && ExtractRel(path, rel, sizeof(rel)) &&
            (strcasecmp(rel, kTrailerBinName) == 0 || strcasecmp(rel, kProbeBinName) == 0)) {
            return;
        }
        const uint64_t sz = static_cast<uint64_t>(size);
        if (m_job) {
            nup_stream_set_size(&m_job->stream, sz);
            mtp_stream_set_known_size(sz);
        } else {
            m_pending_size = sz;
        }
    }

    Result DeleteFile(const char *path) override {
        char rel[256];
        if (ExtractRel(path, rel, sizeof(rel)) && strcasecmp(rel, kTrailerBinName) == 0) {
            m_writing_trailer = false;
            std::vector<uint8_t>().swap(m_trailer_wire);
            m_pending_trailer.clear();
            m_pending_trailer_nup_size = 0;
            return 0;
        }
        if (ExtractRel(path, rel, sizeof(rel)) && strcasecmp(rel, kProbeBinName) == 0) {
            m_writing_probe = false;
            m_reading_probe = false;
            std::vector<uint8_t>().swap(m_probe_req);
            std::vector<uint8_t>().swap(m_probe_rsp);
            return 0;
        }
        if (ExtractRel(path, rel, sizeof(rel)) && m_job && m_paused &&
            (strcasecmp(rel, kResumeJsonName) == 0 || strcasecmp(rel, m_job->filename) == 0)) {
            app_log("MTP stream: paused stream %s cancelled by host", m_job->filename);
            AbortActive();
        }
        return 0;
    }
    Result RenameFile(const char *, const char *) override { return kErrBadPath; }

    Result OpenFile(const char *path, u32 mode, FsFile *out_file) override {
        char rel[256];
        if (!ExtractRel(path, rel, sizeof(rel)) || rel[0] == '\0') return kErrBadPath;

        if ((mode & FsOpenMode_Read) != 0 && (mode & FsOpenMode_Write) == 0) {
            if (m_job && m_paused && strcasecmp(rel, kResumeJsonName) == 0) {
                RefreshResumeJson();
                m_reading_resume_json = true;
                std::memset(out_file, 0, sizeof(*out_file));
                return 0;
            }
            if (strcasecmp(rel, kProbeBinName) == 0 && !m_probe_rsp.empty()) {
                m_reading_probe = true;
                std::memset(out_file, 0, sizeof(*out_file));
                return 0;
            }
            return kErrBadPath;
        }

        if ((mode & FsOpenMode_Write) == 0) return kErrBadPath;

        if (strcasecmp(rel, kTrailerBinName) == 0) {
            m_writing_trailer = true;
            std::memset(out_file, 0, sizeof(*out_file));
            return 0;
        }
        if (strcasecmp(rel, kProbeBinName) == 0) {
            m_writing_probe = true;
            m_probe_req.clear();
            m_probe_rsp.clear();
            std::memset(out_file, 0, sizeof(*out_file));
            return 0;
        }

        if (m_job) {
            if (m_paused && strcasecmp(rel, m_job->filename) == 0 && !nup_stream_failed(&m_job->stream)) {
                m_paused = false;
                nup_stream_set_paused(&m_job->stream, false);
                uint64_t decl = nup_stream_size(&m_job->stream);
                mtp_stream_mark_active(true, (decl > 0 && decl != NUP_STREAM_SIZE_UNKNOWN) ? decl : 0);
                app_log("MTP stream: resuming %s from byte %llu", m_job->filename,
                        static_cast<unsigned long long>(nup_stream_received(&m_job->stream)));
                m_chunk_attached = true;
                std::memset(out_file, 0, sizeof(*out_file));
                return 0;
            }
            if (m_paused) {
                AbortActive();
            } else {
                return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
            }
        }

        MtpStreamJob *job = new MtpStreamJob();
        std::memset(job, 0, sizeof(*job));
        std::snprintf(job->filename, sizeof(job->filename), "%.159s", rel);
        job->to_sd = m_to_sd;
        app_log("MTP stream: receiving %s for Direct Game Install -> %s", job->filename,
                m_to_sd ? "SD Card (HOME)" : "System Memory (NAND)");
        nup_stream_init(&job->stream, job->filename, m_pending_size);
        if (!m_pending_trailer.empty() &&
            (m_pending_size == 0 || m_pending_trailer_nup_size == 0 || m_pending_size == m_pending_trailer_nup_size)) {
            size_t attached = 0;
            for (const auto &sl : m_pending_trailer) {
                if (nup_stream_preload(&job->stream, sl.off, sl.data.data(), sl.data.size())) {
                    attached++;
                }
            }
            app_log("MTP stream: attached %zu pre-seeded trailer slice(s) to %s", attached, job->filename);
        }

        u64 core_mask = 0;
        int here = svcGetCurrentProcessorNumber();
        int worker_core = -2;
        if (R_SUCCEEDED(svcGetInfo(&core_mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0))) {
            for (int c = 0; c < 4; ++c) {
                if (c != here && c != 0 && ((core_mask >> c) & 1)) { worker_core = c; break; }
            }
            if (worker_core == -2) {
                for (int c = 0; c < 4; ++c) {
                    if (c != here && ((core_mask >> c) & 1)) { worker_core = c; break; }
                }
            }
        }
        Result rc = threadCreate(&job->worker, mtp_stream_worker, job, nullptr, 0x100000, 0x34, worker_core);
        if (R_FAILED(rc) && worker_core != -2) {
            rc = threadCreate(&job->worker, mtp_stream_worker, job, nullptr, 0x100000, 0x34, -2);
        }
        if (R_FAILED(rc)) {
            nup_stream_destroy(&job->stream);
            delete job;
            return rc;
        }
        mtp_stream_mark_active(true, (m_pending_size > 0 && m_pending_size < (1024ULL << 30)) ? m_pending_size : 0);
        rc = threadStart(&job->worker);
        if (R_FAILED(rc)) {
            mtp_stream_mark_active(false, 0);
            threadClose(&job->worker);
            nup_stream_destroy(&job->stream);
            delete job;
            return rc;
        }
        job->worker_started = true;
        m_job = job;
        m_paused = false;
        m_chunk_attached = false;
        std::memset(out_file, 0, sizeof(*out_file));
        return 0;
    }

    Result StartJob(const char *rel, uint64_t pending_size) {
        FsFile tmp;
        const uint64_t saved = m_pending_size;
        m_pending_size = pending_size;
        std::string path = std::string(GetName()) + "/" + rel;
        Result rc = OpenFile(path.c_str(), FsOpenMode_Write, &tmp);
        if (R_FAILED(rc)) m_pending_size = saved;
        return rc;
    }

    Result GetFileSize(FsFile *, s64 *out_size) override {
        if (m_reading_resume_json) {
            *out_size = static_cast<s64>(m_resume_json_len);
            return 0;
        }
        if (m_writing_trailer) {
            *out_size = static_cast<s64>(m_trailer_wire.size());
            return 0;
        }
        if (m_reading_probe) {
            *out_size = static_cast<s64>(m_probe_rsp.size());
            return 0;
        }
        if (m_writing_probe) {
            *out_size = static_cast<s64>(m_probe_req.size());
            return 0;
        }
        *out_size = m_job ? static_cast<s64>(nup_stream_received(&m_job->stream)) : 0;
        return 0;
    }

    Result SetFileSize(FsFile *, s64 size) override {
        if (m_writing_trailer || m_writing_probe) return 0;
        if (m_job && size > 0) {
            nup_stream_set_size(&m_job->stream, static_cast<uint64_t>(size));
            mtp_stream_set_known_size(static_cast<uint64_t>(size));
        }
        return 0;
    }

    Result ReadFile(FsFile *, s64 off, void *buf, u64 read_size, u32, u64 *out_bytes_read) override {
        if (m_reading_probe) {
            if (off < 0 || static_cast<size_t>(off) >= m_probe_rsp.size()) {
                *out_bytes_read = 0;
                return 0;
            }
            size_t avail = m_probe_rsp.size() - static_cast<size_t>(off);
            size_t take = read_size < avail ? static_cast<size_t>(read_size) : avail;
            if (take > 0) std::memcpy(buf, m_probe_rsp.data() + off, take);
            *out_bytes_read = take;
            return 0;
        }
        if (m_reading_resume_json) {
            if (off < 0 || static_cast<size_t>(off) >= m_resume_json_len) {
                *out_bytes_read = 0;
                return 0;
            }
            size_t avail = m_resume_json_len - static_cast<size_t>(off);
            size_t take = read_size < avail ? static_cast<size_t>(read_size) : avail;
            std::memcpy(buf, m_resume_json + off, take);
            *out_bytes_read = take;
            return 0;
        }
        *out_bytes_read = 0;
        return kErrBadPath;
    }

    Result WriteFile(FsFile *, s64 off, const void *buf, u64 write_size, u32) override {
        if (off < 0) return kErrBadPath;
        if (m_writing_probe) {
            const uint64_t uoff = static_cast<uint64_t>(off);
            if (uoff > kProbeMaxWire || write_size > kProbeMaxWire - uoff) {
                return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
            }
            const size_t need = static_cast<size_t>(uoff + write_size);
            if (need > m_probe_req.size()) m_probe_req.resize(need);
            if (write_size > 0) std::memcpy(m_probe_req.data() + uoff, buf, static_cast<size_t>(write_size));
            return 0;
        }
        if (m_writing_trailer) {
            const uint64_t uoff = static_cast<uint64_t>(off);
            if (uoff > kTrailerMaxWireBytes || write_size > kTrailerMaxWireBytes - uoff) {
                return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
            }
            const size_t need = static_cast<size_t>(uoff + write_size);
            if (need > m_trailer_wire.size()) {
                m_trailer_wire.resize(need);
            }
            if (write_size > 0) {
                std::memcpy(m_trailer_wire.data() + uoff, buf, static_cast<size_t>(write_size));
            }
            return 0;
        }
        /* Fresh retry of the same .nup from byte 0 while an earlier attempt is
           still paused: drop the paused stream and start a new one, otherwise the
           write at offset 0 would be rejected as out of order. */
        if (off == 0 && m_job && m_chunk_attached && nup_stream_received(&m_job->stream) > 0) {
            char name[160];
            std::snprintf(name, sizeof(name), "%.159s", m_job->filename);
            const uint64_t decl = nup_stream_size(&m_job->stream);
            app_log("MTP stream: %s restarted from byte 0, dropping paused stream at %llu bytes",
                    name, static_cast<unsigned long long>(nup_stream_received(&m_job->stream)));
            AbortActive();
            Result rc = StartJob(name, (decl != NUP_STREAM_SIZE_UNKNOWN) ? decl : m_pending_size);
            if (R_FAILED(rc)) return rc;
        }
        if (!m_job) return kErrBadPath;
        if (nup_stream_write(&m_job->stream, static_cast<uint64_t>(off), buf, static_cast<size_t>(write_size)) != 0) {
            const char *why = nup_stream_error(&m_job->stream);
            app_log("MTP stream: write failed at offset %lld: %s", static_cast<long long>(off),
                    why ? why : "stream stopped");
            return MAKERESULT(Module_Libnx, LibnxError_IoError);
        }
        if (mtp_stream_worker_done(m_job) && !m_job->ok) {
            return MAKERESULT(Module_Libnx, LibnxError_IoError);
        }
        return 0;
    }

    void CloseFile(FsFile *) override {
        if (m_reading_resume_json) {
            m_reading_resume_json = false;
            return;
        }
        if (m_writing_trailer) {
            m_writing_trailer = false;
            ParseTrailerWire();
            return;
        }
        if (m_reading_probe) {
            m_reading_probe = false;
            return;
        }
        if (m_writing_probe) {
            m_writing_probe = false;
            HandleProbeWire();
            return;
        }
        m_chunk_attached = false;
        if (!m_job) return;

        const uint64_t rx   = nup_stream_received(&m_job->stream);
        const uint64_t decl = nup_stream_size(&m_job->stream);
        const bool known = (decl > 0 && decl != NUP_STREAM_SIZE_UNKNOWN);
        const bool worker_failed = mtp_stream_worker_done(m_job) && !m_job->ok;

        if (known && rx > 0 && rx < decl && !nup_stream_failed(&m_job->stream) && !worker_failed) {
            m_paused = true;
            nup_stream_set_paused(&m_job->stream, true);
            RefreshResumeJson();
            mtp_stream_mark_paused(rx, decl, m_job->filename);
            app_log("MTP stream: paused %s at %llu / %llu bytes (reconnect to resume)",
                    m_job->filename, static_cast<unsigned long long>(rx), static_cast<unsigned long long>(decl));
            return;
        }

        nup_stream_get_sha256(&m_job->stream, m_last_sha256, &m_last_size);
        std::snprintf(m_last_name, sizeof(m_last_name), "%.159s", m_job->filename);
        m_last_valid = true;

        nup_stream_finish(&m_job->stream);
        mtp_stream_mark_finalizing();

        if (m_job->worker_started) {
            threadWaitForExit(&m_job->worker);
            threadClose(&m_job->worker);
        }

        ReportResult(m_job->ok, m_job->result_msg);

        nup_stream_destroy(&m_job->stream);
        delete m_job;
        m_job = nullptr;
        m_paused = false;
        m_pending_name[0] = '\0';
        m_pending_size = 0;
        m_pending_trailer.clear();
        m_pending_trailer_nup_size = 0;
    }

    Result GetFileSha256(const char *path, u64 max_len, u8 out_hash[32], u64 *out_hashed_size) override {
        (void)max_len;
        char rel[256];
        if (!ExtractRel(path, rel, sizeof(rel)) || rel[0] == '\0') return kErrBadPath;
        if (m_job && strcasecmp(rel, m_job->filename) == 0) {
            uint64_t bytes = 0;
            nup_stream_get_sha256(&m_job->stream, out_hash, &bytes);
            if (out_hashed_size) *out_hashed_size = bytes;
            return 0;
        }
        if (m_last_valid && strcasecmp(rel, m_last_name) == 0) {
            std::memcpy(out_hash, m_last_sha256, 32);
            if (out_hashed_size) *out_hashed_size = m_last_size;
            return 0;
        }
        return MAKERESULT(Module_Libnx, LibnxError_NotFound);
    }

    Result CreateDirectory(const char *) override { return kErrBadPath; }
    Result DeleteDirectoryRecursively(const char *) override { return kErrBadPath; }
    Result RenameDirectory(const char *, const char *) override { return kErrBadPath; }

    Result OpenDirectory(const char *, u32, FsDir *out_dir) override {
        m_dir_emitted = false;
        if (m_job && m_paused) RefreshResumeJson();
        std::memset(out_dir, 0, sizeof(*out_dir));
        return 0;
    }
    Result ReadDirectory(FsDir *, s64 *out_total_entries, size_t max_entries, FsDirectoryEntry *buf) override {
        if (m_job && m_paused && !m_dir_emitted && max_entries > 0 && buf) {
            std::memset(&buf[0], 0, sizeof(buf[0]));
            std::snprintf(buf[0].name, sizeof(buf[0].name), "%s", kResumeJsonName);
            buf[0].type = FsDirEntryType_File;
            buf[0].file_size = static_cast<s64>(m_resume_json_len);
            m_dir_emitted = true;
            *out_total_entries = 1;
            return 0;
        }
        *out_total_entries = 0;
        return 0;
    }
    Result GetDirectoryEntryCount(FsDir *, s64 *out_count) override {
        *out_count = (m_job && m_paused) ? 1 : 0;
        return 0;
    }
    void CloseDirectory(FsDir *) override {}

private:
    MtpStreamJob *m_job = nullptr;
    bool          m_to_sd = false;
    bool          m_paused = false;
    /* True when the current write handle was attached to an already paused stream. */
    bool          m_chunk_attached = false;
    bool          m_reading_resume_json = false;
    bool          m_dir_emitted = false;
    bool          m_writing_trailer = false;
    bool          m_writing_probe = false;
    bool          m_reading_probe = false;
    std::vector<uint8_t> m_probe_req;
    std::vector<uint8_t> m_probe_rsp;

    void HandleProbeWire() {
        m_probe_rsp.resize(24u + OV_PROBE_MAX_MSG + 16u * OV_PROBE_MAX_RANGES);
        size_t n = ov_stream_probe_handle_wire(m_probe_req.data(), m_probe_req.size(),
                                               m_probe_rsp.data(), m_probe_rsp.size());
        std::vector<uint8_t>().swap(m_probe_req);
        m_probe_rsp.resize(n);
        if (n >= 24u) {
            uint32_t st = ReadLe32(m_probe_rsp.data() + 12);
            uint32_t rc = ReadLe32(m_probe_rsp.data() + 16);
            uint32_t ml = ReadLe32(m_probe_rsp.data() + 20);
            if (st == OV_PROBE_ERROR && ml > 0 && 24u + ml <= n) {
                std::string msg(reinterpret_cast<const char *>(m_probe_rsp.data() + 24), ml);
                app_log("MTP stream probe rejected: %s", msg.c_str());
            } else {
                app_log("MTP stream probe: status=%u ranges=%u", st, rc);
            }
        }
    }
    struct TrailerSlice {
        uint64_t off;
        std::vector<uint8_t> data;
    };
    std::vector<uint8_t>      m_trailer_wire;
    uint64_t                  m_pending_trailer_nup_size = 0;
    std::vector<TrailerSlice> m_pending_trailer;

    static uint32_t ReadLe32(const uint8_t *p) {
        return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
               (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
    }
    static uint64_t ReadLe64(const uint8_t *p) {
        return static_cast<uint64_t>(ReadLe32(p)) | (static_cast<uint64_t>(ReadLe32(p + 4)) << 32);
    }

    void ParseTrailerWire() {
        m_pending_trailer.clear();
        m_pending_trailer_nup_size = 0;
        const size_t n = m_trailer_wire.size();
        const uint8_t *p = m_trailer_wire.data();
        if (n < 24 || std::memcmp(p, "OVNUPTR1", 8) != 0) {
            app_log("MTP stream: ignoring invalid trailer blob (%zu bytes)", n);
            std::vector<uint8_t>().swap(m_trailer_wire);
            return;
        }
        const uint64_t nup_size = ReadLe64(p + 8);
        const uint32_t count = ReadLe32(p + 16);
        if (count == 0 || count > NUP_STREAM_PRELOAD_MAX_SLICES) {
            app_log("MTP stream: ignoring trailer blob with bad slice count %u", count);
            std::vector<uint8_t>().swap(m_trailer_wire);
            return;
        }
        size_t pos = 24;
        size_t total_bytes = 0;
        std::vector<TrailerSlice> parsed;
        parsed.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            if (pos + 16 > n) {
                parsed.clear();
                break;
            }
            const uint64_t off = ReadLe64(p + pos);
            const uint64_t len = ReadLe64(p + pos + 8);
            pos += 16;
            if (len == 0 || len > n - pos || len > NUP_STREAM_PRELOAD_MAX_BYTES - total_bytes) {
                parsed.clear();
                break;
            }
            TrailerSlice sl;
            sl.off = off;
            sl.data.assign(p + pos, p + pos + static_cast<size_t>(len));
            parsed.push_back(std::move(sl));
            pos += static_cast<size_t>(len);
            total_bytes += static_cast<size_t>(len);
        }
        std::vector<uint8_t>().swap(m_trailer_wire);
        if (parsed.size() != count) {
            app_log("MTP stream: truncated or malformed trailer blob");
            return;
        }
        m_pending_trailer_nup_size = nup_size;
        m_pending_trailer = std::move(parsed);
        app_log("MTP stream: pre-seeded %zu trailer slice(s) (%zu bytes) for .nup size %llu",
                m_pending_trailer.size(), total_bytes, static_cast<unsigned long long>(nup_size));
    }
    char          m_pending_name[160] = "";
    uint64_t      m_pending_size = 0;
    char          m_resume_json[512] = "";
    size_t        m_resume_json_len = 0;
    u8            m_last_sha256[32] = {};
    uint64_t      m_last_size = 0;
    char          m_last_name[160] = "";
    bool          m_last_valid = false;

    static void ReportResult(bool ok, const char *msg);

    void RefreshResumeJson() {
        if (!m_job) { m_resume_json[0] = '\0'; m_resume_json_len = 0; return; }
        u8 hash[32] = {};
        uint64_t hbytes = 0;
        nup_stream_get_sha256(&m_job->stream, hash, &hbytes);
        char hex[65];
        sha256_to_hex(hash, hex);
        char esc[320];
        size_t o = 0;
        for (const char *p = m_job->filename; *p && o + 2 < sizeof(esc); ++p) {
            if (*p == '"' || *p == '\\') esc[o++] = '\\';
            esc[o++] = *p;
        }
        esc[o] = '\0';
        int n = std::snprintf(
            m_resume_json, sizeof(m_resume_json),
            "{\"name\":\"%s\",\"total_size\":%llu,\"written\":%llu,\"to_sd\":%s,\"sha256\":\"%s\"}\n",
            esc,
            static_cast<unsigned long long>(nup_stream_size(&m_job->stream)),
            static_cast<unsigned long long>(hbytes),
            m_to_sd ? "true" : "false",
            hex);
        m_resume_json_len = (n > 0 && static_cast<size_t>(n) < sizeof(m_resume_json)) ? static_cast<size_t>(n) : 0;
    }

    void AbortActive() {
        if (!m_job) return;
        nup_stream_fail(&m_job->stream, "MTP session stopped.");
        if (m_job->worker_started) {
            threadWaitForExit(&m_job->worker);
            threadClose(&m_job->worker);
        }
        mtp_stream_mark_active(false, 0);
        nup_stream_destroy(&m_job->stream);
        delete m_job;
        m_job = nullptr;
        m_paused = false;
        m_chunk_attached = false;
    }

    bool ExtractRel(const char *in, char *out, size_t out_sz) const {
        if (!in || !out || out_sz == 0) return false;
        const char *p = in;
        if (*p == '/') ++p;
        if (strncasecmp(p, "streamsd:", 9) == 0) p += 9;
        else if (strncasecmp(p, "stream:", 7) == 0) p += 7;
        while (*p == '/') ++p;
        if (has_bad_rel_chars(p)) return false;
        std::snprintf(out, out_sz, "%s", p);
        return true;
    }
};

Mutex      g_mtp_mutex;
OvMtpState g_mtp_shared;
bool       g_mtp_running = false;
bool       g_root_user_usb = false; // OFF on every boot; session opt-in only
bool       g_stream_active = false;
uint64_t   g_known_file_size = 0;
uint64_t   g_xfer_start_ticks = 0;
uint64_t   g_last_offset = 0;
char       g_xfer_filename[256] = "";
uint64_t   g_xfer_bytes_in_file = 0;
bool       g_chunk_started = false;
bool       g_xfer_file_counted = false;
bool       g_xfer_is_internal = false;

static bool is_internal_mtp_file(const char *path) {
    if (!path || !path[0]) return false;
    const char *base = std::strrchr(path, '/');
    base = base ? base + 1 : path;
    const char *colon = std::strrchr(base, ':');
    if (colon) base = colon + 1;
    return strcasecmp(base, ".ov_nup_trailer.bin") == 0 ||
           strcasecmp(base, ".ov_stream_probe.bin") == 0 ||
           strcasecmp(base, ".ov_resume.json") == 0 ||
           strcasecmp(base, OV_TURBO_FILENAME) == 0;
}

static void mtp_turbo_on_begin(const char *storage_display, const char *base_dir) {
    mutexLock(&g_mtp_mutex);
    g_mtp_shared.session_open = true;
    g_mtp_shared.transferring = true;
    g_mtp_shared.stream_finalizing = false;
    g_mtp_shared.has_error = false;
    g_xfer_start_ticks = armGetSystemTick();
    g_xfer_bytes_in_file = 0;
    g_mtp_shared.file_bytes_done = 0;
    g_mtp_shared.file_bytes_total = 0;
    g_mtp_shared.speed_mbps = 0.0;
    std::snprintf(g_mtp_shared.op_label, sizeof(g_mtp_shared.op_label), "TURBO");
    if (storage_display && storage_display[0]) {
        std::snprintf(g_mtp_shared.active_storage, sizeof(g_mtp_shared.active_storage), "%.63s", storage_display);
    }
    std::snprintf(g_mtp_shared.current_file, sizeof(g_mtp_shared.current_file), "%.255s", base_dir ? base_dir : "");
    std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text), "Turbo Folder: unpacking stream...");
    mutexUnlock(&g_mtp_mutex);
}

static void mtp_turbo_on_progress(uint32_t files_done, uint32_t total_files,
                                  uint64_t bytes_done, uint64_t total_bytes,
                                  uint64_t chunk_bytes, const char *cur_relpath) {
    mutexLock(&g_mtp_mutex);
    g_mtp_shared.transferring = true;
    g_mtp_shared.session_bytes += chunk_bytes;
    g_xfer_bytes_in_file += chunk_bytes;
    g_mtp_shared.file_bytes_done = bytes_done;
    g_mtp_shared.file_bytes_total = total_bytes;
    if (cur_relpath && cur_relpath[0]) {
        std::snprintf(g_mtp_shared.current_file, sizeof(g_mtp_shared.current_file), "%.255s", cur_relpath);
    }
    std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                  "Turbo: %u/%u files", files_done, total_files);
    uint64_t ns = armTicksToNs(armGetSystemTick() - g_xfer_start_ticks);
    if (ns > 5000000ULL && g_xfer_bytes_in_file > 0) {
        g_mtp_shared.speed_mbps =
            (static_cast<double>(g_xfer_bytes_in_file) / (1024.0 * 1024.0)) /
            (static_cast<double>(ns) / 1e9);
    }
    mutexUnlock(&g_mtp_mutex);
}

static void mtp_turbo_on_end(bool ok, uint32_t files_done, uint64_t bytes_done, const char *err_msg) {
    mutexLock(&g_mtp_mutex);
    g_mtp_shared.transferring = false;
    g_mtp_shared.files_transferred += files_done;
    if (ok) {
        g_mtp_shared.file_bytes_done = bytes_done;
        g_mtp_shared.file_bytes_total = bytes_done;
        std::snprintf(g_mtp_shared.op_label, sizeof(g_mtp_shared.op_label), "IDLE");
        std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                      "Turbo Folder: unpacked %u files (%.2f MB)",
                      files_done, static_cast<double>(bytes_done) / (1024.0 * 1024.0));
    } else {
        g_mtp_shared.has_error = true;
        std::snprintf(g_mtp_shared.op_label, sizeof(g_mtp_shared.op_label), "ERROR");
        std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                      "Turbo error: %.130s", (err_msg && err_msg[0]) ? err_msg : "unpack failed");
    }
    mutexUnlock(&g_mtp_mutex);
}

static void mtp_stream_mark_active(bool active, uint64_t known_size) {
    mutexLock(&g_mtp_mutex);
    g_stream_active = active;
    if (active) {
        g_known_file_size = known_size;
        g_mtp_shared.stream_finalizing = false;
        g_mtp_shared.stream_done_ok = false;
        g_mtp_shared.has_error = false;
    } else {
        g_mtp_shared.stream_finalizing = false;
    }
    mutexUnlock(&g_mtp_mutex);
}

static void mtp_stream_set_known_size(uint64_t size) {
    mutexLock(&g_mtp_mutex);
    if (g_stream_active && size > 0 && size < (1024ULL << 30) * 1024ULL) {
        g_known_file_size = size;
        if (g_mtp_shared.transferring) g_mtp_shared.file_bytes_total = size;
    }
    mutexUnlock(&g_mtp_mutex);
}

static void mtp_stream_mark_finalizing(void) {
    mutexLock(&g_mtp_mutex);
    if (g_stream_active) {
        g_mtp_shared.stream_finalizing = true;
        g_mtp_shared.transferring = false;
        std::snprintf(g_mtp_shared.op_label, sizeof(g_mtp_shared.op_label), "FINALIZING");
        if (std::strncmp(g_mtp_shared.status_text, "Direct Stream", 13) != 0) {
            std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                          "Stream received — Installing to HOME (please wait)...");
        }
    }
    mutexUnlock(&g_mtp_mutex);
}

static void mtp_stream_mark_paused(uint64_t rx, uint64_t total, const char *name) {
    mutexLock(&g_mtp_mutex);
    g_mtp_shared.transferring = false;
    g_mtp_shared.stream_finalizing = false;
    std::snprintf(g_mtp_shared.op_label, sizeof(g_mtp_shared.op_label), "PAUSED");
    std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                  "USB paused (%.2f / %.2f GB) — reconnect cable to resume %s",
                  static_cast<double>(rx) / (1024.0 * 1024.0 * 1024.0),
                  static_cast<double>(total) / (1024.0 * 1024.0 * 1024.0),
                  name ? name : "");
    mutexUnlock(&g_mtp_mutex);
}

void update_storage_and_name(const char *raw_path) {
    const char *p = raw_path ? raw_path : "";
    if (*p == '/') ++p;
    if (strncasecmp(p, "spider:", 7) == 0) {
        std::snprintf(g_mtp_shared.active_storage, sizeof(g_mtp_shared.active_storage), "1: Project Spider (NAND)");
        p += 7;
        while (*p == '/') ++p;
    } else if (strncasecmp(p, "user:", 5) == 0) {
        std::snprintf(g_mtp_shared.active_storage, sizeof(g_mtp_shared.active_storage), "5: Root USER NAND (user:/)");
        p += 5;
        while (*p == '/') ++p;
    } else if (strncasecmp(p, "sdmc:", 5) == 0) {
        std::snprintf(g_mtp_shared.active_storage, sizeof(g_mtp_shared.active_storage), "2: SD Card");
        p += 5;
        while (*p == '/') ++p;
    } else if (strncasecmp(p, "streamsd:", 9) == 0) {
        std::snprintf(g_mtp_shared.active_storage, sizeof(g_mtp_shared.active_storage), "4: Direct NUP Install (SD Card)");
        p += 9;
        while (*p == '/') ++p;
    } else if (strncasecmp(p, "stream:", 7) == 0) {
        std::snprintf(g_mtp_shared.active_storage, sizeof(g_mtp_shared.active_storage), "3: Direct NUP Install (NAND)");
        p += 7;
        while (*p == '/') ++p;
    }
    std::snprintf(g_mtp_shared.current_file, sizeof(g_mtp_shared.current_file), "%.255s", p[0] ? p : "/");
}

void mtp_callback(const haze::CallbackData *data) {
    if (!data) return;
    mutexLock(&g_mtp_mutex);
    switch (data->type) {
        case haze::CallbackType_OpenSession:
            g_mtp_shared.session_open = true;
            g_mtp_shared.transferring = false;
            g_mtp_shared.has_error = false;
            std::snprintf(g_mtp_shared.op_label, sizeof(g_mtp_shared.op_label), "IDLE");
            std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                          "Connected to OpenMTP — Ready for drag & drop");
            break;

        case haze::CallbackType_CloseSession:
            g_mtp_shared.session_open = false;
            g_mtp_shared.transferring = false;
            g_xfer_filename[0] = '\0';
            g_xfer_file_counted = false;
            g_xfer_is_internal = false;
            std::snprintf(g_mtp_shared.op_label, sizeof(g_mtp_shared.op_label), "IDLE");
            std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                          "Session closed — Waiting for OpenMTP on Mac...");
            break;

        case haze::CallbackType_WriteBegin: {
            const char *fname = data->file.filename;
            g_xfer_is_internal = is_internal_mtp_file(fname);
            if (g_xfer_is_internal) break;
            const bool same_file = (g_xfer_filename[0] != '\0' && strcasecmp(g_xfer_filename, fname) == 0);
            g_chunk_started = false;
            if (!same_file) {
                std::snprintf(g_xfer_filename, sizeof(g_xfer_filename), "%.255s", fname);
                g_xfer_start_ticks = armGetSystemTick();
                g_xfer_bytes_in_file = 0;
                g_xfer_file_counted = false;
                g_last_offset = 0;
                g_mtp_shared.file_bytes_done = 0;
                g_mtp_shared.speed_mbps = 0.0;
            }
            g_mtp_shared.session_open = true;
            g_mtp_shared.transferring = true;
            g_mtp_shared.stream_finalizing = false;
            g_mtp_shared.stream_done_ok = false;
            g_mtp_shared.has_error = false;
            g_mtp_shared.file_bytes_total = g_stream_active ? g_known_file_size : 0;
            std::snprintf(g_mtp_shared.op_label, sizeof(g_mtp_shared.op_label), "RECEIVING");
            if (!same_file || std::strncmp(g_mtp_shared.status_text, "Direct Stream", 13) != 0) {
                std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                              "Connected to OpenMTP — Receiving file...");
            }
            update_storage_and_name(fname);
            break;
        }

        case haze::CallbackType_WriteProgress: {
            if (g_xfer_is_internal) break;
            /* libhaze passes chunk start in .offset and chunk length in .size */
            uint64_t off = data->progress.offset > 0 ? static_cast<uint64_t>(data->progress.offset) : 0;
            uint64_t sz  = data->progress.size > 0 ? static_cast<uint64_t>(data->progress.size) : 0;
            uint64_t end = off + sz;
            if (!g_chunk_started) {
                g_chunk_started = true;
                if (off == 0) {
                    /* Fresh transfer starting at byte 0 (even if reusing the same filename). */
                    g_xfer_start_ticks = armGetSystemTick();
                    g_xfer_bytes_in_file = 0;
                    g_xfer_file_counted = false;
                    g_last_offset = 0;
                } else {
                    /* Continuation chunk via SendPartialObject: only count bytes above chunk start. */
                    g_last_offset = off;
                }
            }
            if (end > g_last_offset) {
                uint64_t delta = end - g_last_offset;
                g_mtp_shared.session_bytes += delta;
                g_xfer_bytes_in_file += delta;
                g_last_offset = end;
            }
            g_mtp_shared.file_bytes_done = end;
            if (g_known_file_size > 0 && end <= g_known_file_size) {
                g_mtp_shared.file_bytes_total = g_known_file_size;
            } else {
                g_mtp_shared.file_bytes_total = 0;
            }
            uint64_t ns = armTicksToNs(armGetSystemTick() - g_xfer_start_ticks);
            if (ns > 5000000ULL && g_xfer_bytes_in_file > 0) {
                g_mtp_shared.speed_mbps =
                    (static_cast<double>(g_xfer_bytes_in_file) / (1024.0 * 1024.0)) /
                    (static_cast<double>(ns) / 1e9);
            }
            break;
        }

        case haze::CallbackType_WriteEnd: {
            if (g_xfer_is_internal) {
                g_xfer_is_internal = false;
                break;
            }
            g_mtp_shared.transferring = false;
            if (!g_xfer_file_counted) {
                g_mtp_shared.files_transferred++;
                g_xfer_file_counted = true;
            }
            const bool more_chunks_coming =
                g_stream_active && g_known_file_size > 0 && g_mtp_shared.file_bytes_done < g_known_file_size;
            if (more_chunks_coming) {
                /* Intermediate SendPartialObject chunk on an active Direct NUP stream:
                   keep g_known_file_size and g_xfer_filename for the next chunk. */
                break;
            }
            if (g_mtp_shared.file_bytes_done > 0) {
                g_mtp_shared.file_bytes_total = g_mtp_shared.file_bytes_done;
            }
            g_known_file_size = 0;
            if (g_stream_active) {
                g_mtp_shared.stream_finalizing = true;
                std::snprintf(g_mtp_shared.op_label, sizeof(g_mtp_shared.op_label), "FINALIZING");
                if (std::strncmp(g_mtp_shared.status_text, "Direct Stream", 13) != 0) {
                    std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                                  "Stream received — Installing to HOME (please wait)...");
                }
            } else {
                std::snprintf(g_mtp_shared.op_label, sizeof(g_mtp_shared.op_label), "IDLE");
                std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                              "Transfer finished — Ready for more files");
            }
            break;
        }

        case haze::CallbackType_ReadBegin:
            g_mtp_shared.session_open = true;
            g_mtp_shared.transferring = true;
            g_mtp_shared.file_bytes_done = 0;
            g_mtp_shared.file_bytes_total = 0;
            g_mtp_shared.speed_mbps = 0.0;
            g_xfer_start_ticks = armGetSystemTick();
            g_last_offset = 0;
            std::snprintf(g_mtp_shared.op_label, sizeof(g_mtp_shared.op_label), "SENDING");
            std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                          "Connected to OpenMTP — Reading file to Mac...");
            update_storage_and_name(data->file.filename);
            break;

        case haze::CallbackType_ReadProgress: {
            uint64_t off = data->progress.offset > 0 ? static_cast<uint64_t>(data->progress.offset) : 0;
            uint64_t sz  = data->progress.size > 0 ? static_cast<uint64_t>(data->progress.size) : 0;
            if (off > g_last_offset) {
                g_mtp_shared.session_bytes += (off - g_last_offset);
                g_last_offset = off;
            }
            g_mtp_shared.file_bytes_done = off;
            g_mtp_shared.file_bytes_total = sz;
            uint64_t ns = armTicksToNs(armGetSystemTick() - g_xfer_start_ticks);
            if (ns > 5000000ULL) {
                g_mtp_shared.speed_mbps = (static_cast<double>(off) / (1024.0 * 1024.0)) / (static_cast<double>(ns) / 1e9);
            }
            break;
        }

        case haze::CallbackType_ReadEnd:
            g_mtp_shared.transferring = false;
            g_mtp_shared.files_transferred++;
            std::snprintf(g_mtp_shared.op_label, sizeof(g_mtp_shared.op_label), "IDLE");
            std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                          "Connected to OpenMTP — Ready for drag & drop");
            break;

        case haze::CallbackType_CreateFolder:
        case haze::CallbackType_DeleteFile:
        case haze::CallbackType_DeleteFolder:
            update_storage_and_name(data->file.filename);
            break;

        default:
            break;
    }
    mutexUnlock(&g_mtp_mutex);
}


static bool mtp_stream_prog_cb(void *, float frac, const char *stage) {
    mutexLock(&g_mtp_mutex);
    if (stage && stage[0]) {
        int pct = frac >= 0.0f ? static_cast<int>(frac * 100.0f + 0.5f) : 0;
        if (pct > 100) pct = 100;
        std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                      "Direct Stream (%d%%): %.90s", pct, stage);
    }
    mutexUnlock(&g_mtp_mutex);
    return g_mtp_running;
}

void FsNupStream::ReportResult(bool ok, const char *msg) {
    mutexLock(&g_mtp_mutex);
    g_stream_active = false;
    g_mtp_shared.stream_finalizing = false;
    g_mtp_shared.transferring = false;
    g_mtp_shared.has_error = !ok;
    g_mtp_shared.stream_done_ok = ok;
    std::snprintf(g_mtp_shared.op_label, sizeof(g_mtp_shared.op_label), "%s", ok ? "INSTALLED" : "ERROR");
    std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                  "%.159s", (msg && msg[0]) ? msg : (ok ? "Direct NUP installed to HOME!" : "Direct NUP stream failed."));
    mutexUnlock(&g_mtp_mutex);
}



} // namespace

extern "C" {

bool ov_mtp_start(AppState *st) {
    if (g_mtp_running) return true;
    static bool done_mutex_ready = false;
    if (!done_mutex_ready) { mutexInit(&g_stream_done_mutex); done_mutex_ready = true; }

    mutexInit(&g_mtp_mutex);
    g_turbo_hooks.on_begin = mtp_turbo_on_begin;
    g_turbo_hooks.on_progress = mtp_turbo_on_progress;
    g_turbo_hooks.on_end = mtp_turbo_on_end;
    std::memset(&g_mtp_shared, 0, sizeof(g_mtp_shared));
    g_mtp_shared.active = true;
    std::snprintf(g_mtp_shared.op_label, sizeof(g_mtp_shared.op_label), "WAITING");
#ifdef OV_SWITCH1
    std::snprintf(g_mtp_shared.active_storage, sizeof(g_mtp_shared.active_storage), "2: SD Card");
#else
    std::snprintf(g_mtp_shared.active_storage, sizeof(g_mtp_shared.active_storage), "1: Project Spider (NAND)");
#endif
    std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                  "MTP Ready — Plug USB-C into Mac and open OpenMTP");

    haze::FsEntries entries;

    if (st && st->user_info.mounted && ov_fs_ensure_safe_zone()) {
        FsFileSystem *ufs = fsdevGetDeviceFileSystem("user");
        if (ufs) {
            entries.emplace_back(std::make_shared<FsProjectSpider>(ufs));
            g_mtp_shared.user_exposed = true;
        }
    }

    FsFileSystem *sfs = fsdevGetDeviceFileSystem("sdmc");
    if (sfs) {
        entries.emplace_back(std::make_shared<FsSdCard>(sfs));
        g_mtp_shared.sd_exposed = true;
    }

    entries.emplace_back(std::make_shared<FsNupStream>(false));
    if (sfs) entries.emplace_back(std::make_shared<FsNupStream>(true));

    g_mtp_shared.root_user_exposed = false;
    if (ov_root_user_usb_should_expose(g_root_user_usb, st && st->user_info.mounted)) {
        FsFileSystem *ufs_root = fsdevGetDeviceFileSystem("user");
        if (ufs_root) {
            entries.emplace_back(std::make_shared<FsRootUserNand>(ufs_root));
            g_mtp_shared.root_user_exposed = true;
        }
    }

    if (entries.empty()) {
        g_mtp_shared.has_error = true;
        std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                      "Error: No mounted storages available for MTP");
        if (st) st->mtp = g_mtp_shared;
        return false;
    }

    // Standard Nintendo Switch MTP VID/PID (0x057E:0x201D) recognized by OpenMTP / libmtp
    if (!haze::Initialize(mtp_callback, 0x2C, -2, entries, 0x057E, 0x201D)) {
        g_mtp_shared.has_error = true;
        std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                      "Failed to start MTP responder (usbDs busy?)");
        if (st) st->mtp = g_mtp_shared;
        return false;
    }

    g_mtp_running = true;
    if (st) st->mtp = g_mtp_shared;
    return true;
}

void ov_mtp_stop(AppState *st) {
    if (!g_mtp_running) return;
    haze::Exit();
    g_mtp_running = false;
    if (st) {
        st->mtp.active = false;
        st->mtp.session_open = false;
        st->mtp.transferring = false;
        ov_fs_refresh_space(st);
        ov_fs_list_dir(st);
    }
}

void ov_mtp_sync_ui(AppState *st) {
    if (!g_mtp_running || !st) return;
    mutexLock(&g_mtp_mutex);
    st->mtp = g_mtp_shared;
    mutexUnlock(&g_mtp_mutex);
}

bool ov_mtp_is_stream_busy(void) {
    if (!g_mtp_running) return false;
    mutexLock(&g_mtp_mutex);
    bool busy = g_stream_active || g_mtp_shared.stream_finalizing;
    mutexUnlock(&g_mtp_mutex);
    return busy;
}

bool ov_mtp_is_busy(void) {
    if (!g_mtp_running) return false;
    mutexLock(&g_mtp_mutex);
    bool busy = g_stream_active || g_mtp_shared.stream_finalizing || g_mtp_shared.transferring;
    mutexUnlock(&g_mtp_mutex);
    return busy;
}


void ov_mtp_set_root_user_enabled(bool enabled) {
    g_root_user_usb = enabled;
}

bool ov_mtp_root_user_enabled(void) {
    return g_root_user_usb;
}

} // extern "C"

#ifdef OV_MTP_HOST_TEST
/* ===================== Host regression test (NB-12) ===================== */

struct HostConsumerState {
    int started = 0, finished = 0, ok = 0;
    uint64_t consumed = 0;
    int to_sd = -1;
};
static HostConsumerState g_hc;

extern "C" bool ov_nup_install_stream_to_home_target(struct NupStream *stream, bool to_sd,
                                                    bool (*cb)(void *, float, const char *), void *ctx,
                                                    char *out_msg, size_t msgn) {
    (void)cb; (void)ctx;
    g_hc.started++;
    g_hc.to_sd = to_sd ? 1 : 0;
    uint64_t off = 0;
    std::vector<uint8_t> buf(1 << 20);
    bool good = true;
    for (;;) {
        if (nup_stream_read(stream, off, buf.data(), buf.size()) != 0) break;
        off += buf.size();
        g_hc.consumed = off;
    }
    /* Drain the tail (size not a multiple of 1 MiB). */
    uint64_t total = nup_stream_size(stream);
    if (!nup_stream_failed(stream) && total != NUP_STREAM_SIZE_UNKNOWN && off < total) {
        if (nup_stream_read(stream, off, buf.data(), static_cast<size_t>(total - off)) == 0) {
            off = total;
            g_hc.consumed = off;
        }
    }
    good = !nup_stream_failed(stream) && off == nup_stream_size(stream);
    if (out_msg && msgn) std::snprintf(out_msg, msgn, "%s", good ? "ok" : (nup_stream_error(stream) ? nup_stream_error(stream) : "short"));
    g_hc.ok = good ? 1 : 0;
    g_hc.finished++;
    return good;
}

static int g_fails = 0;
#define HCHECK(cond, ...) do { if (!(cond)) { g_fails++; std::printf("FAIL: "); std::printf(__VA_ARGS__); std::printf("\n"); } else { std::printf("ok: "); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static void host_wait_finished(int before) {
    for (int i = 0; i < 500 && g_hc.finished <= before; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

/* One SendPartialObject: OpenFile(write) -> WriteFile(off) -> CloseFile. */
static Result host_partial(haze::FileSystemProxyImpl *fs, const char *path, uint64_t off, const uint8_t *data, size_t n) {
    FsFile f;
    Result rc = fs->OpenFile(path, FsOpenMode_Write | FsOpenMode_Append, &f);
    if (R_FAILED(rc)) return rc;
    rc = n ? fs->WriteFile(&f, static_cast<s64>(off), data, n, 0) : 0;
    fs->CloseFile(&f);
    return rc;
}

int ov_mtp_host_chunk_test() {
    mutexInit(&g_stream_done_mutex);
    const uint64_t CHUNK = 16u << 20;
    const uint64_t TOTAL = 44173283560ULL; /* Elden Ring NUP, > 4 GiB */
    std::vector<uint8_t> chunk(CHUNK, 0x5A);

    /* ---- 1. SD stream: >4 GiB declared via prop list, 3 intermediate chunks ---- */
    {
        FsNupStream fs(true);
        const char *path = "streamsd:/ELDEN RING.nup";
        HCHECK(R_SUCCEEDED(fs.CreateFile(path, 0, 0)), "SD: CreateFile (SendObjectPropList, size 0)");
        fs.SetIncomingObjectSize(path, static_cast<s64>(TOTAL));
        int fin0 = g_hc.finished;
        for (int i = 0; i < 3; i++) {
            Result rc = host_partial(&fs, path, i * CHUNK, chunk.data(), CHUNK);
            HCHECK(R_SUCCEEDED(rc), "SD: chunk %d at offset %llu written", i, (unsigned long long)(i * CHUNK));
            HCHECK(fs.m_job != nullptr, "SD: stream still alive after chunk %d close", i);
            HCHECK(fs.m_paused, "SD: stream paused (not finished) after chunk %d close", i);
            HCHECK(fs.m_job && nup_stream_received(&fs.m_job->stream) == (i + 1) * CHUNK,
                   "SD: received %llu after chunk %d", (unsigned long long)((i + 1) * CHUNK), i);
            HCHECK(fs.m_job && nup_stream_size(&fs.m_job->stream) == TOTAL, "SD: declared size stays %llu", (unsigned long long)TOTAL);
            HCHECK(fs.m_job && !nup_stream_failed(&fs.m_job->stream), "SD: stream not failed after chunk %d", i);
        }
        HCHECK(g_hc.finished == fin0, "SD: installer thread not ended by intermediate chunk closes");
        HCHECK(g_hc.to_sd == 1, "SD: installer targets SD Card HOME");

        /* Disconnect between chunks: resume json reports committed bytes. */
        FsDirectoryEntry ent[4]; s64 total_ent = 0;
        FsDir d; fs.OpenDirectory("streamsd:/", 0, &d);
        fs.ReadDirectory(&d, &total_ent, 4, ent);
        HCHECK(total_ent == 1 && std::strcmp(ent[0].name, ".ov_resume.json") == 0, "SD: paused stream exposes .ov_resume.json");
        FsFile rf; std::vector<char> js(1024, 0); u64 got = 0;
        if (R_SUCCEEDED(fs.OpenFile("streamsd:/.ov_resume.json", FsOpenMode_Read, &rf))) {
            fs.ReadFile(&rf, 0, js.data(), js.size() - 1, 0, &got);
            fs.CloseFile(&rf);
        }
        char want[64]; std::snprintf(want, sizeof(want), "\"written\":%llu", (unsigned long long)(3 * CHUNK));
        char want2[64]; std::snprintf(want2, sizeof(want2), "\"total_size\":%llu", (unsigned long long)TOTAL);
        HCHECK(std::strstr(js.data(), want) && std::strstr(js.data(), want2), "SD: resume json has written=%llu total=%llu (%s)",
               (unsigned long long)(3 * CHUNK), (unsigned long long)TOTAL, js.data());
        HCHECK(fs.m_job && fs.m_paused, "SD: reading resume json does not disturb the paused stream");

        /* Reconnect: Mac re-announces the same file, continues at 48 MiB. */
        HCHECK(R_SUCCEEDED(fs.CreateFile(path, 0, 0)), "SD: CreateFile on resume");
        fs.SetIncomingObjectSize(path, static_cast<s64>(TOTAL));
        HCHECK(R_SUCCEEDED(host_partial(&fs, path, 3 * CHUNK, chunk.data(), CHUNK)), "SD: resume chunk at offset %llu", (unsigned long long)(3 * CHUNK));
        HCHECK(fs.m_job && nup_stream_received(&fs.m_job->stream) == 4 * CHUNK && fs.m_paused, "SD: resumed stream at %llu and paused again", (unsigned long long)(4 * CHUNK));

        /* Different .nup while paused: old stream aborted, new one starts. */
        const char *other = "streamsd:/Cronos.nup";
        HCHECK(R_SUCCEEDED(fs.CreateFile(other, 0, 0)), "SD: CreateFile different nup");
        fs.SetIncomingObjectSize(other, 19741140800LL);
        HCHECK(R_SUCCEEDED(host_partial(&fs, other, 0, chunk.data(), CHUNK)), "SD: different nup starts at 0");
        HCHECK(fs.m_job && std::strcmp(fs.m_job->filename, "Cronos.nup") == 0, "SD: active stream is the new file");
        HCHECK(fs.m_job && nup_stream_received(&fs.m_job->stream) == CHUNK && fs.m_paused, "SD: new stream paused after its first chunk");
        HCHECK(fs.m_job && nup_stream_size(&fs.m_job->stream) == 19741140800ULL, "SD: new stream has its own declared size");

        /* Fresh retry of the same nup from offset 0 while paused. */
        HCHECK(R_SUCCEEDED(fs.CreateFile(other, 0, 0)), "SD: CreateFile same nup retry");
        fs.SetIncomingObjectSize(other, 19741140800LL);
        HCHECK(R_SUCCEEDED(host_partial(&fs, other, 0, chunk.data(), CHUNK)), "SD: same nup restarted from offset 0");
        HCHECK(fs.m_job && nup_stream_received(&fs.m_job->stream) == CHUNK && !nup_stream_failed(&fs.m_job->stream),
               "SD: restarted stream received exactly the first chunk");
        HCHECK(R_SUCCEEDED(host_partial(&fs, other, CHUNK, chunk.data(), CHUNK)), "SD: restarted stream continues at 16 MiB");

        /* Host cancels the paused stream by deleting .ov_resume.json. */
        fs.DeleteFile("streamsd:/.ov_resume.json");
        HCHECK(fs.m_job == nullptr && !fs.m_paused, "SD: cancel deletes the paused stream");
    }

    /* ---- 2. NAND stream: small declared size, final chunk commits ---- */
    {
        FsNupStream fs(false);
        const char *path = "stream:/small.nup";
        const uint64_t small_chunk = 1u << 20;
        const uint64_t small_total = 3 * small_chunk + 12345;
        std::vector<uint8_t> sc(small_chunk, 0x33);
        fs.CreateFile(path, 0, 0);
        fs.SetIncomingObjectSize(path, static_cast<s64>(small_total));
        int fin0 = g_hc.finished;
        for (int i = 0; i < 3; i++) {
            HCHECK(R_SUCCEEDED(host_partial(&fs, path, i * small_chunk, sc.data(), small_chunk)), "NAND: chunk %d", i);
            HCHECK(fs.m_job && fs.m_paused, "NAND: paused after intermediate chunk %d", i);
        }
        std::vector<uint8_t> tail(12345, 0x44);
        HCHECK(R_SUCCEEDED(host_partial(&fs, path, 3 * small_chunk, tail.data(), tail.size())), "NAND: final chunk");
        host_wait_finished(fin0);
        HCHECK(fs.m_job == nullptr, "NAND: stream closed after final chunk");
        HCHECK(g_hc.finished == fin0 + 1 && g_hc.ok == 1, "NAND: installer finished successfully at full size");
        HCHECK(g_hc.consumed == small_total, "NAND: installer consumed all %llu bytes", (unsigned long long)small_total);
        u8 h[32]; u64 hs = 0;
        HCHECK(R_SUCCEEDED(fs.GetFileSha256(path, 0, h, &hs)) && hs == small_total, "NAND: SHA-256 size is full file (%llu)", (unsigned long long)hs);
    }

    /* ---- 3. Non-chunked SendObject with unknown size still finishes on close ---- */
    {
        FsNupStream fs(false);
        const char *path = "stream:/nosize.nup";
        fs.CreateFile(path, 0, 0);
        int fin0 = g_hc.finished;
        FsFile f;
        fs.OpenFile(path, FsOpenMode_Write, &f);
        fs.WriteFile(&f, 0, chunk.data(), 4096, 0);
        fs.CloseFile(&f);
        host_wait_finished(fin0);
        HCHECK(fs.m_job == nullptr && g_hc.finished == fin0 + 1, "unknown size: single SendObject close finishes the stream");
    }

    /* ---- 4. Regression witness: without a declared size, an intermediate close ends the stream ---- */
    {
        FsNupStream fs(true);
        const char *path = "streamsd:/undeclared.nup";
        fs.CreateFile(path, 0, 0);
        int fin0 = g_hc.finished;
        host_partial(&fs, path, 0, chunk.data(), CHUNK);
        host_wait_finished(fin0);
        bool ended = fs.m_job == nullptr;
        Result rc = host_partial(&fs, path, CHUNK, chunk.data(), CHUNK);
        HCHECK(ended && R_FAILED(rc), "undeclared size reproduces the old failure (documents why the size must be propagated)");
        if (fs.m_job) fs.AbortActive();
    }

    /* ---- 5. Session counters across multi-chunk SendPartialObject + internal trailer file ---- */
    {
        std::memset(&g_mtp_shared, 0, sizeof(g_mtp_shared));
        g_xfer_filename[0] = '\0';
        g_xfer_file_counted = false;
        g_xfer_is_internal = false;
        g_stream_active = true;
        g_known_file_size = 4 * CHUNK;

        /* Internal .ov_nup_trailer.bin upload must not bump files_transferred or session_bytes */
        haze::CallbackData cb{};
        cb.type = haze::CallbackType_WriteBegin;
        std::snprintf(cb.file.filename, sizeof(cb.file.filename), "streamsd:/.ov_nup_trailer.bin");
        mtp_callback(&cb);
        cb.type = haze::CallbackType_WriteProgress;
        cb.progress.offset = 0;
        cb.progress.size = 4096;
        mtp_callback(&cb);
        cb.type = haze::CallbackType_WriteEnd;
        std::snprintf(cb.file.filename, sizeof(cb.file.filename), "streamsd:/.ov_nup_trailer.bin");
        mtp_callback(&cb);
        HCHECK(g_mtp_shared.files_transferred == 0 && g_mtp_shared.session_bytes == 0,
               "counters: .ov_nup_trailer.bin does not inflate files_transferred or session_bytes");

        /* 4 chunks of 16 MiB for Cronos.nup must count as 1 file and exactly 64 MiB (not 160 MiB!) */
        for (int i = 0; i < 4; ++i) {
            cb.type = haze::CallbackType_WriteBegin;
            std::snprintf(cb.file.filename, sizeof(cb.file.filename), "streamsd:/Cronos.nup");
            mtp_callback(&cb);
            cb.type = haze::CallbackType_WriteProgress;
            cb.progress.offset = static_cast<s64>(i * CHUNK);
            cb.progress.size = static_cast<s64>(CHUNK);
            mtp_callback(&cb);
            cb.type = haze::CallbackType_WriteEnd;
            std::snprintf(cb.file.filename, sizeof(cb.file.filename), "streamsd:/Cronos.nup");
            mtp_callback(&cb);
        }
        HCHECK(g_mtp_shared.files_transferred == 1,
               "counters: 4 SendPartialObject chunks count as 1 file (got %u)", g_mtp_shared.files_transferred);
        HCHECK(g_mtp_shared.session_bytes == 4 * CHUNK,
               "counters: 4 chunks of 16 MiB sum to exactly 64 MiB (got %llu)",
               static_cast<unsigned long long>(g_mtp_shared.session_bytes));
        g_stream_active = false;
    }

    std::printf(g_fails ? "HOST CHUNK TEST: %d failure(s)\n" : "HOST CHUNK TEST: all passed\n", g_fails);
    return g_fails ? 1 : 0;
}
#endif
