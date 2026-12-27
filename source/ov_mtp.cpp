#include "ov_mtp.h"
#include "ov_fs.h"
#include "ov_safety.h"
#include "ov_nup.h"
#include "nup_stream.h"
#include <haze.h>
#include <switch.h>
#include <cstdio>
#include <cstring>
#include <memory>
#include <strings.h>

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
           strcasecmp(dot, ".tar") == 0;
}
constexpr Result kErrBadPath = MAKERESULT(Module_Libnx, LibnxError_BadInput);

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

    Result GetEntryType(const char *path, FsDirEntryType *out_entry_type) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe))) return kErrBadPath;
        return fsFsGetEntryType(m_fs, safe, out_entry_type);
    }

    Result CreateFile(const char *path, s64 size, u32 option) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || IsRoot(safe)) return kErrBadPath;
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
        return fsFsDeleteFile(m_fs, safe);
    }

    Result RenameFile(const char *old_path, const char *new_path) override {
        char safe_old[FS_MAX_PATH], safe_new[FS_MAX_PATH];
        if (!MakeSafePath(old_path, safe_old, sizeof(safe_old)) || IsRoot(safe_old)) return kErrBadPath;
        if (!MakeSafePath(new_path, safe_new, sizeof(safe_new)) || IsRoot(safe_new)) return kErrBadPath;
        return fsFsRenameFile(m_fs, safe_old, safe_new);
    }

    Result OpenFile(const char *path, u32 mode, FsFile *out_file) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || IsRoot(safe)) return kErrBadPath;
        return fsFsOpenFile(m_fs, safe, mode, out_file);
    }

    Result GetFileSize(FsFile *file, s64 *out_size) override {
        return fsFileGetSize(file, out_size);
    }

    Result SetFileSize(FsFile *file, s64 size) override {
        return fsFileSetSize(file, size);
    }

    Result ReadFile(FsFile *file, s64 off, void *buf, u64 read_size, u32 option, u64 *out_bytes_read) override {
        return fsFileRead(file, off, buf, read_size, option, out_bytes_read);
    }

    Result WriteFile(FsFile *file, s64 off, const void *buf, u64 write_size, u32 option) override {
        return fsFileWrite(file, off, buf, write_size, option);
    }

    void CloseFile(FsFile *file) override {
        fsFileClose(file);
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
        return fsFsDeleteDirectoryRecursively(m_fs, safe);
    }

    Result RenameDirectory(const char *old_path, const char *new_path) override {
        char safe_old[FS_MAX_PATH], safe_new[FS_MAX_PATH];
        if (!MakeSafePath(old_path, safe_old, sizeof(safe_old)) || IsRoot(safe_old)) return kErrBadPath;
        if (!MakeSafePath(new_path, safe_new, sizeof(safe_new)) || IsRoot(safe_new)) return kErrBadPath;
        return fsFsRenameDirectory(m_fs, safe_old, safe_new);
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

    Result GetEntryType(const char *path, FsDirEntryType *out_entry_type) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe))) return kErrBadPath;
        return fsFsGetEntryType(m_fs, safe, out_entry_type);
    }

    Result CreateFile(const char *path, s64 size, u32 option) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || std::strcmp(safe, "/") == 0) return kErrBadPath;
        if (size >= kBigFileThreshold) {
            option |= FsCreateOption_BigFile;
        }
        return fsFsCreateFile(m_fs, safe, size, option);
    }

    Result DeleteFile(const char *path) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || std::strcmp(safe, "/") == 0) return kErrBadPath;
        return fsFsDeleteFile(m_fs, safe);
    }

    Result RenameFile(const char *old_path, const char *new_path) override {
        char safe_old[FS_MAX_PATH], safe_new[FS_MAX_PATH];
        if (!MakeSafePath(old_path, safe_old, sizeof(safe_old))) return kErrBadPath;
        if (!MakeSafePath(new_path, safe_new, sizeof(safe_new))) return kErrBadPath;
        return fsFsRenameFile(m_fs, safe_old, safe_new);
    }

    Result OpenFile(const char *path, u32 mode, FsFile *out_file) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe))) return kErrBadPath;
        return fsFsOpenFile(m_fs, safe, mode, out_file);
    }

    Result GetFileSize(FsFile *file, s64 *out_size) override {
        return fsFileGetSize(file, out_size);
    }

    Result SetFileSize(FsFile *file, s64 size) override {
        return fsFileSetSize(file, size);
    }

    Result ReadFile(FsFile *file, s64 off, void *buf, u64 read_size, u32 option, u64 *out_bytes_read) override {
        return fsFileRead(file, off, buf, read_size, option, out_bytes_read);
    }

    Result WriteFile(FsFile *file, s64 off, const void *buf, u64 write_size, u32 option) override {
        return fsFileWrite(file, off, buf, write_size, option);
    }

    void CloseFile(FsFile *file) override {
        fsFileClose(file);
    }

    Result CreateDirectory(const char *path) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || std::strcmp(safe, "/") == 0) return kErrBadPath;
        return fsFsCreateDirectory(m_fs, safe);
    }

    Result DeleteDirectoryRecursively(const char *path) override {
        char safe[FS_MAX_PATH];
        if (!MakeSafePath(path, safe, sizeof(safe)) || std::strcmp(safe, "/") == 0) return kErrBadPath;
        return fsFsDeleteDirectoryRecursively(m_fs, safe);
    }

    Result RenameDirectory(const char *old_path, const char *new_path) override {
        char safe_old[FS_MAX_PATH], safe_new[FS_MAX_PATH];
        if (!MakeSafePath(old_path, safe_old, sizeof(safe_old))) return kErrBadPath;
        if (!MakeSafePath(new_path, safe_new, sizeof(safe_new))) return kErrBadPath;
        return fsFsRenameDirectory(m_fs, safe_old, safe_new);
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
// Storage 3: "3: Direct NUP Install (Stream)" — Virtual USB-C -> NAND HOME Sink
// Streams incoming .nup bytes directly into SeedSwap NupStream + HomePrebuild
// with zero temporary copy on SD or NAND!
// =========================================================================
struct MtpStreamJob {
    NupStream stream;
    Thread    worker;
    bool      worker_started;
    bool      ok;
    char      filename[160];
    char      result_msg[320];
};

static bool mtp_stream_prog_cb(void *ctx, float frac, const char *stage);
static void mtp_stream_mark_active(bool active, uint64_t known_size);
static void mtp_stream_mark_finalizing(void);

static void mtp_stream_worker(void *arg) {
    MtpStreamJob *job = static_cast<MtpStreamJob *>(arg);
    if (!job) return;
    job->ok = ov_nup_install_stream_to_home(&job->stream, mtp_stream_prog_cb, job,
                                            job->result_msg, sizeof(job->result_msg));
}

class FsNupStream final : public haze::FileSystemProxyImpl {
public:
    FsNupStream() = default;
    ~FsNupStream() { AbortActive(); }

    const char *GetName() const override { return "stream:"; }
    const char *GetDisplayName() const override { return "3: Direct NUP Install (Stream)"; }
    bool MultiThreadTransfer(s64, bool) override { return false; }

    Result GetTotalSpace(const char *, s64 *out) override {
        uint64_t fb = 0;
        if (ov_nup_nand_home_free(&fb)) { *out = static_cast<s64>(fb); return 0; }
        *out = 64LL << 30;
        return 0;
    }

    Result GetFreeSpace(const char *, s64 *out) override {
        uint64_t fb = 0;
        if (ov_nup_nand_home_free(&fb)) { *out = static_cast<s64>(fb); return 0; }
        *out = 64LL << 30;
        return 0;
    }

    Result GetEntryType(const char *path, FsDirEntryType *out_entry_type) override {
        char rel[256];
        if (!ExtractRel(path, rel, sizeof(rel))) return kErrBadPath;
        if (rel[0] == '\0') {
            *out_entry_type = FsDirEntryType_Dir;
            return 0;
        }
        if (m_pending_name[0] && strcasecmp(rel, m_pending_name) == 0) {
            *out_entry_type = FsDirEntryType_File;
            return 0;
        }
        return MAKERESULT(Module_Libnx, LibnxError_NotFound);
    }

    Result CreateFile(const char *path, s64 size, u32) override {
        char rel[256];
        if (!ExtractRel(path, rel, sizeof(rel)) || rel[0] == '\0') return kErrBadPath;
        const char *dot = std::strrchr(rel, '.');
        if (!dot || strcasecmp(dot, ".nup") != 0) return kErrBadPath;
        if (m_job) return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
        std::snprintf(m_pending_name, sizeof(m_pending_name), "%.159s", rel);
        m_pending_size = size > 0 ? static_cast<uint64_t>(size) : 0;
        return 0;
    }

    Result DeleteFile(const char *) override { return 0; }
    Result RenameFile(const char *, const char *) override { return kErrBadPath; }

    Result OpenFile(const char *path, u32 mode, FsFile *out_file) override {
        if ((mode & FsOpenMode_Write) == 0) return kErrBadPath;
        if (m_job) return MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
        char rel[256];
        if (!ExtractRel(path, rel, sizeof(rel)) || rel[0] == '\0') return kErrBadPath;

        MtpStreamJob *job = new MtpStreamJob();
        std::memset(job, 0, sizeof(*job));
        std::snprintf(job->filename, sizeof(job->filename), "%.159s", rel);
        uint64_t init_sz = m_pending_size > 0 ? m_pending_size : (1024ULL << 30);
        nup_stream_init(&job->stream, job->filename, init_sz);

        /* Run converter on a different core than the main UI thread and at lower
         * priority (0x34 > 0x2C) so heavy CPU work (100+ MB NSO SHA/LZ4/patching)
         * can never starve the cooperative main UI thread on Horizon OS. */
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
        std::memset(out_file, 0, sizeof(*out_file));
        return 0;
    }

    Result GetFileSize(FsFile *, s64 *out_size) override {
        *out_size = m_job ? static_cast<s64>(nup_stream_received(&m_job->stream)) : 0;
        return 0;
    }

    Result SetFileSize(FsFile *, s64 size) override {
        if (m_job && size > 0) {
            mutexLock(&m_job->stream.mutex);
            if (m_job->stream.write_pos == 0) {
                m_job->stream.size = static_cast<uint64_t>(size);
            }
            mutexUnlock(&m_job->stream.mutex);
        }
        return 0;
    }

    Result ReadFile(FsFile *, s64, void *, u64, u32, u64 *out_bytes_read) override {
        *out_bytes_read = 0;
        return kErrBadPath;
    }

    Result WriteFile(FsFile *, s64 off, const void *buf, u64 write_size, u32) override {
        if (!m_job) return kErrBadPath;
        if (nup_stream_write(&m_job->stream, static_cast<uint64_t>(off), buf, static_cast<size_t>(write_size)) != 0) {
            return MAKERESULT(Module_Libnx, LibnxError_IoError);
        }
        return 0;
    }

    void CloseFile(FsFile *) override {
        if (!m_job) return;
        mutexLock(&m_job->stream.mutex);
        m_job->stream.size = m_job->stream.write_pos;
        mutexUnlock(&m_job->stream.mutex);
        nup_stream_finish(&m_job->stream);
        mtp_stream_mark_finalizing();

        if (m_job->worker_started) {
            threadWaitForExit(&m_job->worker);
            threadClose(&m_job->worker);
        }

        // Report final install result into live MTP UI banner
        ReportResult(m_job->ok, m_job->result_msg);

        nup_stream_destroy(&m_job->stream);
        delete m_job;
        m_job = nullptr;
        m_pending_name[0] = '\0';
        m_pending_size = 0;
    }

    Result CreateDirectory(const char *) override { return kErrBadPath; }
    Result DeleteDirectoryRecursively(const char *) override { return kErrBadPath; }
    Result RenameDirectory(const char *, const char *) override { return kErrBadPath; }

    Result OpenDirectory(const char *, u32, FsDir *out_dir) override {
        std::memset(out_dir, 0, sizeof(*out_dir));
        return 0;
    }
    Result ReadDirectory(FsDir *, s64 *out_total_entries, size_t, FsDirectoryEntry *) override {
        *out_total_entries = 0;
        return 0;
    }
    Result GetDirectoryEntryCount(FsDir *, s64 *out_count) override {
        *out_count = 0;
        return 0;
    }
    void CloseDirectory(FsDir *) override {}

private:
    MtpStreamJob *m_job = nullptr;
    char          m_pending_name[160] = "";
    uint64_t      m_pending_size = 0;

    static void ReportResult(bool ok, const char *msg);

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
    }

    bool ExtractRel(const char *in, char *out, size_t out_sz) const {
        if (!in || !out || out_sz == 0) return false;
        const char *p = in;
        if (*p == '/') ++p;
        if (strncasecmp(p, "stream:", 7) == 0) p += 7;
        while (*p == '/') ++p;
        if (has_bad_rel_chars(p)) return false;
        std::snprintf(out, out_sz, "%s", p);
        return true;
    }
};

Mutex      g_mtp_mutex;
OvMtpState g_mtp_shared;
bool       g_mtp_running = false;
bool       g_stream_active = false;
uint64_t   g_known_file_size = 0;
uint64_t   g_xfer_start_ticks = 0;
uint64_t   g_last_offset = 0;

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

void update_storage_and_name(const char *raw_path) {
    const char *p = raw_path ? raw_path : "";
    if (*p == '/') ++p;
    if (strncasecmp(p, "spider:", 7) == 0) {
        std::snprintf(g_mtp_shared.active_storage, sizeof(g_mtp_shared.active_storage), "1: Project Spider (NAND)");
        p += 7;
        while (*p == '/') ++p;
    } else if (strncasecmp(p, "sdmc:", 5) == 0) {
        std::snprintf(g_mtp_shared.active_storage, sizeof(g_mtp_shared.active_storage), "2: SD Card");
        p += 5;
        while (*p == '/') ++p;
    } else if (strncasecmp(p, "stream:", 7) == 0) {
        std::snprintf(g_mtp_shared.active_storage, sizeof(g_mtp_shared.active_storage), "3: Direct NUP Install (Stream)");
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
            std::snprintf(g_mtp_shared.op_label, sizeof(g_mtp_shared.op_label), "IDLE");
            std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                          "Session closed — Waiting for OpenMTP on Mac...");
            break;

        case haze::CallbackType_WriteBegin:
            g_mtp_shared.session_open = true;
            g_mtp_shared.transferring = true;
            g_mtp_shared.stream_finalizing = false;
            g_mtp_shared.stream_done_ok = false;
            g_mtp_shared.has_error = false;
            g_mtp_shared.file_bytes_done = 0;
            g_mtp_shared.file_bytes_total = g_stream_active ? g_known_file_size : 0;
            g_mtp_shared.speed_mbps = 0.0;
            g_xfer_start_ticks = armGetSystemTick();
            g_last_offset = 0;
            std::snprintf(g_mtp_shared.op_label, sizeof(g_mtp_shared.op_label), "RECEIVING");
            std::snprintf(g_mtp_shared.status_text, sizeof(g_mtp_shared.status_text),
                          "Connected to OpenMTP — Receiving file...");
            update_storage_and_name(data->file.filename);
            break;

        case haze::CallbackType_WriteProgress: {
            /* libhaze passes chunk start in .offset and chunk length in .size */
            uint64_t off = data->progress.offset > 0 ? static_cast<uint64_t>(data->progress.offset) : 0;
            uint64_t sz  = data->progress.size > 0 ? static_cast<uint64_t>(data->progress.size) : 0;
            uint64_t end = off + sz;
            if (end > g_last_offset) {
                g_mtp_shared.session_bytes += (end - g_last_offset);
                g_last_offset = end;
            }
            g_mtp_shared.file_bytes_done = end;
            if (g_known_file_size > 0 && end <= g_known_file_size) {
                g_mtp_shared.file_bytes_total = g_known_file_size;
            } else {
                g_mtp_shared.file_bytes_total = 0;
            }
            uint64_t ns = armTicksToNs(armGetSystemTick() - g_xfer_start_ticks);
            if (ns > 5000000ULL) {
                g_mtp_shared.speed_mbps = (static_cast<double>(end) / (1024.0 * 1024.0)) / (static_cast<double>(ns) / 1e9);
            }
            break;
        }

        case haze::CallbackType_WriteEnd:
            g_mtp_shared.transferring = false;
            g_mtp_shared.files_transferred++;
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

    mutexInit(&g_mtp_mutex);
    std::memset(&g_mtp_shared, 0, sizeof(g_mtp_shared));
    g_mtp_shared.active = true;
    std::snprintf(g_mtp_shared.op_label, sizeof(g_mtp_shared.op_label), "WAITING");
    std::snprintf(g_mtp_shared.active_storage, sizeof(g_mtp_shared.active_storage), "1: Project Spider (NAND)");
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

    entries.emplace_back(std::make_shared<FsNupStream>());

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

} // extern "C"
