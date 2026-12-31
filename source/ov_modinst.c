#include "ov_modinst.h"
#include "ov_safety.h"

#include <ctype.h>
#include <fcntl.h>
#include <time.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#ifdef __SWITCH__
#include <switch.h>
#endif

void app_log(const char *fmt, ...);

// Large I/O block: 4 MiB (falls back to 1 MiB / 256 KiB if the heap is tight).
#define IOBUF_BIG   (4 * 1024 * 1024)
#define IOBUF_MID   (1 * 1024 * 1024)
#define IOBUF_SMALL (256 * 1024)
// Progress callback (UI redraw + cancel poll) cadence.
#define PUMP_INTERVAL_NS   (150ULL * 1000000ULL)
#define PATHCAP 768

#ifdef OV_SWITCH1
static const char *g_contents  = "sdmc:/atmosphere/contents";
#else
static const char *g_contents  = "sdmc:/kaihen/contents";
#endif
static const char *g_manifests = "sdmc:/switch/ouncevault/mod_manifests";
static const char *g_stage[OV_MOD_STAGE_DIRS] = {
    "user:/project_spider/mods",
    "sdmc:/switch/ouncevault/mods",
    "sdmc:/mods",
};
static const char *g_stage_label[OV_MOD_STAGE_DIRS] = { "NAND USB", "SD", "SD /mods" };

void ov_modinst_set_roots(const char *contents_root, const char *manifest_dir,
                          const char *stage_user, const char *stage_sd, const char *stage_sd2) {
    if (contents_root) g_contents = contents_root;
    if (manifest_dir) g_manifests = manifest_dir;
    if (stage_user) g_stage[0] = stage_user;
    if (stage_sd) g_stage[1] = stage_sd;
    if (stage_sd2) g_stage[2] = stage_sd2;
}

// ---------------------------------------------------------------- small utils
static bool path_exists(const char *p) { struct stat sb; return stat(p, &sb) == 0; }
static bool dir_exists(const char *p) { struct stat sb; return stat(p, &sb) == 0 && S_ISDIR(sb.st_mode); }

static bool is_hex16(const char *s) {
    if (!s || strlen(s) != 16) return false;
    for (int i = 0; i < 16; i++) if (!isxdigit((unsigned char)s[i])) return false;
    return true;
}

static void upper16(const char *in, char *out) {
    for (int i = 0; i < 16; i++) out[i] = (char)toupper((unsigned char)in[i]);
    out[16] = 0;
}

// Last parent directory successfully ensured (install is single-threaded).
static char g_dir_cache[PATHCAP];
static bool g_dir_cache_valid = false;

static void dir_cache_reset(void) {
    g_dir_cache_valid = false;
}

static bool mkdir_p(const char *dir) {
    char *tmp = strdup(dir);
    if (!tmp) return false;
    size_t len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') tmp[--len] = 0;
    char *colon = strchr(tmp, ':');
    char *p = (colon && colon[1] == '/') ? colon + 2 : tmp;
    for (; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (tmp[0] && !dir_exists(tmp)) mkdir(tmp, 0777);
            *p = '/';
        }
    }
    if (!dir_exists(tmp)) mkdir(tmp, 0777);
    bool ok = dir_exists(tmp);
    free(tmp);
    return ok;
}

static bool mkdir_parent(const char *file) {
    char tmp[PATHCAP];
    size_t fl = strlen(file);
    if (fl >= sizeof(tmp)) return false;
    memcpy(tmp, file, fl + 1);
    char *slash = strrchr(tmp, '/');
    if (!slash) return true;
    *slash = 0;
    // Same parent as the previous file (typical for Paks/Movies folders): skip all stat/mkdir.
    if (g_dir_cache_valid && strcmp(g_dir_cache, tmp) == 0) return true;
    bool ok = mkdir_p(tmp);
    if (ok && strlen(tmp) < sizeof(g_dir_cache)) {
        strcpy(g_dir_cache, tmp);
        g_dir_cache_valid = true;
    }
    return ok;
}

static bool ends_with_ci(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && strcasecmp(s + a - b, suf) == 0;
}

// ---------------------------------------------------------------- classification
bool ov_modinst_is_seedswap_protected(const char *rel) {
    if (!rel) return false;
    while (*rel == '/') rel++;
    static const char *prot[] = { "exefs.seedswap", "standin.seedswap", "romfs.replace" };
    for (size_t i = 0; i < 3; i++) {
        size_t n = strlen(prot[i]);
        if (strncasecmp(rel, prot[i], n) == 0 && (rel[n] == 0 || rel[n] == '/')) return true;
    }
    // Never let a mod plant SeedSwap marker names anywhere deeper either.
    const char *p = rel;
    while ((p = strchr(p, '/')) != NULL) {
        p++;
        for (size_t i = 0; i < 3; i++) {
            size_t n = strlen(prot[i]);
            if (strncasecmp(p, prot[i], n) == 0 && (p[n] == 0 || p[n] == '/')) return true;
        }
    }
    return false;
}

static bool is_layer_dir(const char *c) {
    return strcasecmp(c, "romfs") == 0 || strcasecmp(c, "exefs") == 0 ||
           strcasecmp(c, "cheats") == 0 || strcasecmp(c, "exefs_patches") == 0;
}

static bool is_seedswap_name(const char *c) {
    return strcasecmp(c, "exefs.seedswap") == 0 || strcasecmp(c, "standin.seedswap") == 0 ||
           strcasecmp(c, "romfs.replace") == 0;
}

// Try to parse comps[start..] as a layout. Returns 1 match, 0 no match.

// Join comps[from..n) into out. Returns false if too long.
static bool join_comps(char comps[][256], int from, int n, const char *prefix, char *out, size_t cap) {
    size_t pos = 0;
    out[0] = 0;
    if (prefix) {
        size_t pl = strlen(prefix);
        if (pl + 1 >= cap) return false;
        memcpy(out, prefix, pl);
        pos = pl;
    }
    for (int k = from; k < n; k++) {
        size_t l = strlen(comps[k]);
        if (pos + l + 2 >= cap) return false;
        if (pos && out[pos - 1] != '/') out[pos++] = '/';
        memcpy(out + pos, comps[k], l);
        pos += l;
    }
    out[pos] = 0;
    return true;
}

// nx2-flow style payload after <TID>: mods/..., modsets/<name>/..., exefs_patches/...
// Returns 1 if handled (mapped or ignored container), 0 if not an nx2 payload.
static int nx2_payload(char comps[][256], int n, int payload, OvModPathInfo *out) {
    if (payload >= n) return 0;
    const char *c = comps[payload];
    int from = -1;
    const char *prefix = NULL;
    if (strcasecmp(c, "mods") == 0) {
        if (payload + 1 >= n) { out->ignored = true; return 1; }
        from = payload + 1;
        if (strcasecmp(comps[from], "exefs") != 0) prefix = "romfs/";
    } else if (strcasecmp(c, "modsets") == 0) {
        if (payload + 1 >= n) { out->ignored = true; return 1; }
        if (payload + 2 >= n) { out->ignored = true; return 1; }
        from = payload + 2;
        const char *f = comps[from];
        if (strcasecmp(f, "exefs") != 0 && strcasecmp(f, "romfs") != 0 &&
            strcasecmp(f, "exefs_patches") != 0 && strcasecmp(f, "cheats") != 0)
            prefix = "romfs/";
    } else if (strcasecmp(c, "exefs_patches") == 0) {
        from = payload;
    } else {
        return 0;
    }
    if (!join_comps(comps, from, n, prefix, out->rel, sizeof(out->rel))) { out->unsafe = true; return 1; }
    if (ov_modinst_is_seedswap_protected(out->rel)) out->protected_ss = true;
    return 1;
}

static int try_layout(char comps[][256], int n, int start, OvModPathInfo *out) {
    int i = start;
    int payload = -1;
    bool has_tid = false;
    bool nx2 = false;
    char tid[20] = "";
    if (i >= n) return 0;
    if (strcasecmp(comps[i], "atmosphere") == 0 || strcasecmp(comps[i], "kaihen") == 0) {
        if (i + 2 < n && strcasecmp(comps[i + 1], "contents") == 0 && is_hex16(comps[i + 2])) {
            has_tid = true; upper16(comps[i + 2], tid); payload = i + 3;
        } else return 0;
    } else if (strcasecmp(comps[i], "contents") == 0) {
        if (i + 1 < n && is_hex16(comps[i + 1])) {
            has_tid = true; upper16(comps[i + 1], tid); payload = i + 2;
        } else return 0;
    } else if (strcasecmp(comps[i], "nx2-flow") == 0) {
        if (i + 1 < n && is_hex16(comps[i + 1])) {
            has_tid = true; upper16(comps[i + 1], tid); payload = i + 2;
            nx2 = true;
        } else return 0;
    } else if (is_hex16(comps[i])) {
        has_tid = true; upper16(comps[i], tid); payload = i + 1;
    } else if (is_layer_dir(comps[i])) {
        payload = i;
    } else {
        return 0;
    }
    out->has_tid = has_tid;
    snprintf(out->tid_hex, sizeof(out->tid_hex), "%s", tid);
    out->rel[0] = 0;
    if (payload >= n) {
        // directory entry of the container itself
        out->ignored = true;
        return 1;
    }
    if (nx2 || strcasecmp(comps[payload], "mods") == 0 || strcasecmp(comps[payload], "modsets") == 0) {
        int h = nx2_payload(comps, n, payload, out);
        if (h) return 1;
        if (nx2 && !is_layer_dir(comps[payload])) {
            // nx2-flow/<TID>/<other>: ignore unknown entries (e.g. metadata files)
            out->ignored = true;
            return 1;
        }
    }
    // Build rel
    size_t pos = 0;
    for (int k = payload; k < n; k++) {
        size_t l = strlen(comps[k]);
        if (pos + l + 2 >= sizeof(out->rel)) { out->unsafe = true; return 1; }
        if (pos) out->rel[pos++] = '/';
        memcpy(out->rel + pos, comps[k], l);
        pos += l;
    }
    out->rel[pos] = 0;
    if (!is_layer_dir(comps[payload])) {
        if (is_seedswap_name(comps[payload])) out->protected_ss = true;
        else out->ignored = true;   // e.g. unknown file at TID root
    }
    if (ov_modinst_is_seedswap_protected(out->rel)) out->protected_ss = true;
    return 1;
}

bool ov_modinst_classify(const char *entry_path, OvModPathInfo *out) {
    memset(out, 0, sizeof(*out));
    if (!entry_path || !entry_path[0]) { out->ignored = true; return false; }

    char *norm = (char *)malloc(PATHCAP);
    if (!norm) { out->ignored = true; return false; }
    size_t L = strlen(entry_path);
    if (L >= PATHCAP) { free(norm); out->unsafe = true; return false; }
    // normalise separators
    for (size_t i = 0; i <= L; i++) norm[i] = (entry_path[i] == '\\') ? '/' : entry_path[i];
    // absolute?
    if (norm[0] == '/' || (isalpha((unsigned char)norm[0]) && norm[1] == ':')) {
        free(norm); out->unsafe = true; return false;
    }
    // split
    static const int MAXC = 48;
    char (*comps)[256] = calloc((size_t)MAXC, 256);
    if (!comps) { free(norm); out->ignored = true; return false; }
    int n = 0;
    char *save = norm;
    char *tok = save;
    bool bad = false;
    for (char *p = norm;; p++) {
        if (*p == '/' || *p == 0) {
            char c = *p;
            *p = 0;
            if (tok[0] && strcmp(tok, ".") != 0) {
                if (strcmp(tok, "..") == 0) { bad = true; break; }
                if (strlen(tok) >= 256 || n >= MAXC) { bad = true; break; }
                for (const unsigned char *q = (const unsigned char *)tok; *q; q++) {
                    if (*q < 0x20 || *q == ':') { bad = true; break; }
                }
                if (bad) break;
                strcpy(comps[n++], tok);
            }
            if (c == 0) break;
            tok = p + 1;
        }
    }
    free(norm);
    if (bad) { free(comps); out->unsafe = true; return false; }
    if (n == 0) { free(comps); out->ignored = true; return false; }
    for (int k = 0; k < n; k++) {
        if (strcasecmp(comps[k], "__MACOSX") == 0 || strcasecmp(comps[k], ".DS_Store") == 0 ||
            strncmp(comps[k], "._", 2) == 0 || strcasecmp(comps[k], ".Spotlight-V100") == 0 ||
            strcasecmp(comps[k], ".fseventsd") == 0 || strcasecmp(comps[k], ".Trashes") == 0) {
            free(comps); out->ignored = true; return false;
        }
    }
    int r = try_layout(comps, n, 0, out);
    if (!r && n >= 2) {
        // one-level wrapper folder
        OvModPathInfo tmp;
        memset(&tmp, 0, sizeof(tmp));
        r = try_layout(comps, n, 1, &tmp);
        if (r) *out = tmp;
    }
    free(comps);
    if (!r) { out->ignored = true; return false; }
    return !out->ignored;
}

// ---------------------------------------------------------------- ZIP reader (streaming, ZIP64)
typedef struct {
    int fd;
    uint64_t cd_off;
    uint64_t entries;
    uint64_t cd_pos;     // current position in central directory
    uint64_t index;
} ZipReader;

typedef struct {
    char name[PATHCAP];
    uint16_t flags;
    uint16_t method;
    uint32_t crc;
    uint64_t csize;
    uint64_t usize;
    uint64_t lho;
    bool is_dir;
} ZipEntry;

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

static bool fd_read_full(int fd, void *buf, size_t n) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, p + got, n - got);
        if (r < 0) { if (errno == EINTR) continue; return false; }
        if (r == 0) return false;
        got += (size_t)r;
    }
    return true;
}

static bool read_at(int fd, uint64_t off, void *buf, size_t n) {
    if (lseek(fd, (off_t)off, SEEK_SET) == (off_t)-1) return false;
    return fd_read_full(fd, buf, n);
}

static bool zip_open(ZipReader *z, const char *path) {
    memset(z, 0, sizeof(*z));
    z->fd = open(path, O_RDONLY);
    if (z->fd < 0) return false;
    off_t fsz = lseek(z->fd, 0, SEEK_END);
    if (fsz < 22) { close(z->fd); z->fd = -1; return false; }
    uint64_t size = (uint64_t)fsz;
    uint64_t tail = size < 65557 ? size : 65557;
    uint8_t *buf = (uint8_t *)malloc((size_t)tail);
    if (!buf) { close(z->fd); z->fd = -1; return false; }
    if (!read_at(z->fd, size - tail, buf, (size_t)tail)) { free(buf); close(z->fd); z->fd = -1; return false; }
    int64_t e = -1;
    for (int64_t i = (int64_t)tail - 22; i >= 0; i--) {
        if (rd32(buf + i) == 0x06054b50u) { e = i; break; }
    }
    if (e < 0) { free(buf); close(z->fd); z->fd = -1; return false; }
    uint64_t eocd_off = size - tail + (uint64_t)e;
    z->entries = rd16(buf + e + 10);
    uint64_t cd_size = rd32(buf + e + 12);
    z->cd_off = rd32(buf + e + 16);
    free(buf);
    if (z->entries == 0xFFFF || cd_size == 0xFFFFFFFFu || z->cd_off == 0xFFFFFFFFu) {
        uint8_t loc[20];
        if (eocd_off >= 20 && read_at(z->fd, eocd_off - 20, loc, 20) && rd32(loc) == 0x07064b50u) {
            uint64_t z64 = rd64(loc + 8);
            uint8_t h[56];
            if (read_at(z->fd, z64, h, 56) && rd32(h) == 0x06064b50u) {
                z->entries = rd64(h + 32);
                z->cd_off = rd64(h + 48);
            } else { close(z->fd); z->fd = -1; return false; }
        } else { close(z->fd); z->fd = -1; return false; }
    }
    z->cd_pos = z->cd_off;
    z->index = 0;
    return true;
}

static void zip_close(ZipReader *z) { if (z->fd >= 0) close(z->fd); z->fd = -1; }

// returns 1 entry, 0 end, -1 error
static int zip_next(ZipReader *z, ZipEntry *en) {
    if (z->index >= z->entries) return 0;
    uint8_t h[46];
    if (!read_at(z->fd, z->cd_pos, h, 46) || rd32(h) != 0x02014b50u) return -1;
    memset(en, 0, sizeof(*en));
    en->flags = rd16(h + 8);
    en->method = rd16(h + 10);
    en->crc = rd32(h + 16);
    en->csize = rd32(h + 20);
    en->usize = rd32(h + 24);
    uint16_t nlen = rd16(h + 28), xlen = rd16(h + 30), clen = rd16(h + 32);
    en->lho = rd32(h + 42);
    if (nlen >= sizeof(en->name)) return -1;
    if (!fd_read_full(z->fd, en->name, nlen)) return -1;
    en->name[nlen] = 0;
    uint8_t *extra = NULL;
    if (xlen) {
        extra = (uint8_t *)malloc(xlen);
        if (!extra) return -1;
        if (!fd_read_full(z->fd, extra, xlen)) { free(extra); return -1; }
        size_t p = 0;
        while (p + 4 <= xlen) {
            uint16_t id = rd16(extra + p), sz = rd16(extra + p + 2);
            if (p + 4 + sz > xlen) break;
            if (id == 0x0001) {
                size_t q = p + 4, end = p + 4 + sz;
                if (en->usize == 0xFFFFFFFFu && q + 8 <= end) { en->usize = rd64(extra + q); q += 8; }
                if (en->csize == 0xFFFFFFFFu && q + 8 <= end) { en->csize = rd64(extra + q); q += 8; }
                if (en->lho == 0xFFFFFFFFu && q + 8 <= end) { en->lho = rd64(extra + q); q += 8; }
                break;
            }
            p += 4 + sz;
        }
        free(extra);
    }
    size_t nl = strlen(en->name);
    en->is_dir = (nl > 0 && (en->name[nl - 1] == '/' || en->name[nl - 1] == '\\'));
    z->cd_pos += 46 + nlen + xlen + clen;
    z->index++;
    return 1;
}

typedef struct {
    OvModProgressFn cb;
    void *ctx;
    uint64_t done, total;
    int files_done, files_total;
    const char *cur;
    uint64_t last_pump_ns;
    bool pumped_once;
    bool cancelled;
} Prog;

static uint64_t mono_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

// The UI callback redraws a full 1280x720 software frame and waits for VSync
// (~30-40 ms). Calling it every 256 KiB capped installs at ~5-6 MB/s, so it is
// now invoked at most ~once per 150 ms (first call and final call always run).
static bool prog_pump(Prog *p, uint64_t add, bool force) {
    if (!p) return true;
    p->done += add;
    if (!p->cb || p->cancelled) return !p->cancelled;
    uint64_t now = mono_ns();
    if (!force && p->pumped_once && now - p->last_pump_ns < PUMP_INTERVAL_NS) return true;
    p->pumped_once = true;
    p->last_pump_ns = now;
    if (!p->cb(p->ctx, p->done, p->total, p->files_done, p->files_total, p->cur)) {
        p->cancelled = true;
        return false;
    }
    return true;
}

static bool fd_write_all(int fd, const uint8_t *buf, size_t n) {
    size_t off = 0;
    while (off < n) {
        ssize_t w = write(fd, buf + off, n - off);
        if (w < 0) { if (errno == EINTR) continue; return false; }
        if (w == 0) return false;
        off += (size_t)w;
    }
    return true;
}

// Create/truncate destination and pre-size it so the filesystem allocates the
// cluster chain once instead of extending it on (almost) every write.
static int open_output(const char *dst, uint64_t size) {
    int fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return -1;
    if (size > 0 && size <= (uint64_t)INT64_MAX) (void)ftruncate(fd, (off_t)size);
    return fd;
}

// Extract current zip entry data to out_fd (<0 = discard / just verify). Returns 0 ok.
static int zip_extract_data(ZipReader *z, const ZipEntry *en, int out_fd, Prog *p,
                            uint8_t *inbuf, size_t in_sz, uint8_t *outbuf, size_t out_sz) {
    uint8_t lh[30];
    if (!read_at(z->fd, en->lho, lh, 30) || rd32(lh) != 0x04034b50u) return -1;
    uint64_t data = en->lho + 30 + rd16(lh + 26) + rd16(lh + 28);
    if (lseek(z->fd, (off_t)data, SEEK_SET) == (off_t)-1) return -1;
    if (en->flags & 1) return -2; // encrypted
    uint32_t crc = crc32(0L, Z_NULL, 0);
    uint64_t written = 0;
    if (en->method == 0) {
        uint64_t left = en->csize;
        while (left > 0) {
            size_t want = left < in_sz ? (size_t)left : in_sz;
            ssize_t got = read(z->fd, inbuf, want);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) return -1;
            crc = crc32(crc, inbuf, (uInt)got);
            if (out_fd >= 0 && !fd_write_all(out_fd, inbuf, (size_t)got)) return -3;
            written += (uint64_t)got;
            left -= (uint64_t)got;
            if (!prog_pump(p, (uint64_t)got, false)) return -4;
        }
    } else if (en->method == 8) {
        z_stream s;
        memset(&s, 0, sizeof(s));
        if (inflateInit2(&s, -MAX_WBITS) != Z_OK) return -1;
        uint64_t left = en->csize;
        int ret = Z_OK;
        int rc = 0;
        while (ret != Z_STREAM_END) {
            if (s.avail_in == 0) {
                if (left == 0) { rc = -1; break; }
                size_t want = left < in_sz ? (size_t)left : in_sz;
                ssize_t got = read(z->fd, inbuf, want);
                if (got < 0 && errno == EINTR) continue;
                if (got <= 0) { rc = -1; break; }
                left -= (uint64_t)got;
                s.next_in = inbuf;
                s.avail_in = (uInt)got;
            }
            s.next_out = outbuf;
            s.avail_out = (uInt)out_sz;
            ret = inflate(&s, Z_NO_FLUSH);
            if (ret != Z_OK && ret != Z_STREAM_END && ret != Z_BUF_ERROR) { rc = -1; break; }
            size_t produced = out_sz - s.avail_out;
            if (produced) {
                crc = crc32(crc, outbuf, (uInt)produced);
                if (out_fd >= 0 && !fd_write_all(out_fd, outbuf, produced)) { rc = -3; break; }
                written += produced;
                if (!prog_pump(p, produced, false)) { rc = -4; break; }
            } else if (ret == Z_BUF_ERROR && s.avail_in == 0 && left == 0) {
                rc = -1; break;
            }
        }
        inflateEnd(&s);
        if (rc) return rc;
    } else {
        return -5; // unsupported compression
    }
    if (written != en->usize) return -1;
    if ((uint32_t)crc != en->crc) return -6;
    return 0;
}

// ---------------------------------------------------------------- folder walking
typedef struct {
    // generic visitor over files of a staged mod; rel is path relative to mod root
    int (*visit)(void *vctx, const char *rel, const char *full, uint64_t size, bool is_dir);
    void *vctx;
    int depth_err;
} Walker;

static int walk_dir(Walker *w, const char *root, const char *rel, int depth) {
    if (depth > 32) return 0;
    char *dir = (char *)malloc(PATHCAP);
    if (!dir) return -1;
    if (rel[0]) snprintf(dir, PATHCAP, "%s/%s", root, rel);
    else snprintf(dir, PATHCAP, "%s", root);
    DIR *d = opendir(dir);
    free(dir);
    if (!d) return -1;
    int rc = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char *crel = (char *)malloc(PATHCAP);
        char *full = (char *)malloc(PATHCAP);
        if (!crel || !full) { free(crel); free(full); rc = -1; break; }
        if (rel[0]) snprintf(crel, PATHCAP, "%s/%s", rel, de->d_name);
        else snprintf(crel, PATHCAP, "%s", de->d_name);
        snprintf(full, PATHCAP, "%s/%s", root, crel);
        struct stat sb;
        if (stat(full, &sb) == 0) {
            if (S_ISDIR(sb.st_mode)) {
                rc = w->visit(w->vctx, crel, full, 0, true);
                if (rc == 0) rc = walk_dir(w, root, crel, depth + 1);
            } else if (S_ISREG(sb.st_mode)) {
                rc = w->visit(w->vctx, crel, full, (uint64_t)sb.st_size, false);
            }
        }
        free(crel);
        free(full);
        if (rc) break;
    }
    closedir(d);
    return rc;
}

// ---------------------------------------------------------------- analysis
typedef struct {
    OvStagedMod *m;
    char first_tid[20];
    int  tid_files;
    int  raw_files;
} Analyze;

static void analyze_entry(Analyze *a, const char *rel, uint64_t size, bool is_dir) {
    OvModPathInfo pi;
    bool ok = ov_modinst_classify(rel, &pi);
    OvStagedMod *m = a->m;
    if (pi.unsafe) { m->rejected++; return; }
    if (!ok || pi.protected_ss) {
        if (pi.protected_ss) m->rejected++;
        return;
    }
    if (strncasecmp(pi.rel, "romfs", 5) == 0) m->has_romfs = true;
    else if (strncasecmp(pi.rel, "exefs/", 6) == 0 || strcasecmp(pi.rel, "exefs") == 0) m->has_exefs = true;
    else if (strncasecmp(pi.rel, "cheats", 6) == 0) m->has_cheats = true;
    if (is_dir) return;
    m->files++;
    m->unpacked += size;
    if (pi.has_tid) {
        a->tid_files++;
        if (!a->first_tid[0]) snprintf(a->first_tid, sizeof(a->first_tid), "%s", pi.tid_hex);
        else if (strcmp(a->first_tid, pi.tid_hex) != 0) m->multi_tid = true;
    } else {
        a->raw_files++;
    }
}

static int analyze_visit(void *vctx, const char *rel, const char *full, uint64_t size, bool is_dir) {
    (void)full;
    Analyze *a = (Analyze *)vctx;
    a->m->size += size;
    analyze_entry(a, rel, size, is_dir);
    return 0;
}

static void analyze_finish(Analyze *a) {
    OvStagedMod *m = a->m;
    if (m->files == 0) {
        m->valid = false;
        snprintf(m->note, sizeof(m->note), "No romfs/exefs files recognised");
        return;
    }
    m->valid = true;
    if (a->tid_files > 0) {
        m->tid_known = true;
        snprintf(m->tid_hex, sizeof(m->tid_hex), "%s", a->first_tid);
        m->needs_game_pick = false;
    } else {
        m->tid_known = false;
        m->needs_game_pick = true;
    }
    if (m->multi_tid) snprintf(m->note, sizeof(m->note), "Multiple Title IDs: each file goes to its own TID");
    else if (m->rejected) snprintf(m->note, sizeof(m->note), "%d unsafe/SeedSwap entries will be skipped", m->rejected);
}

static void analyze_mod(OvStagedMod *m) {
    Analyze a;
    memset(&a, 0, sizeof(a));
    a.m = m;
    if (m->is_zip) {
        struct stat sb;
        if (stat(m->path, &sb) == 0) m->size = (uint64_t)sb.st_size;
        ZipReader z;
        if (!zip_open(&z, m->path)) {
            m->valid = false;
            snprintf(m->note, sizeof(m->note), "Not a readable ZIP archive");
            return;
        }
        ZipEntry *en = (ZipEntry *)malloc(sizeof(ZipEntry));
        if (!en) { zip_close(&z); return; }
        int r;
        while ((r = zip_next(&z, en)) == 1) analyze_entry(&a, en->name, en->usize, en->is_dir);
        free(en);
        zip_close(&z);
        if (r < 0 && m->files == 0) {
            m->valid = false;
            snprintf(m->note, sizeof(m->note), "Corrupt ZIP central directory");
            return;
        }
    } else {
        // If the staged folder itself is named romfs/exefs/TID/atmosphere..., prefix its name.
        Walker w = { analyze_visit, &a, 0 };
        walk_dir(&w, m->path, "", 0);
    }
    analyze_finish(&a);
}

// For staged folders whose own name carries layout meaning (e.g. mods/romfs/...),
// we classify "<foldername>/<rel>". Implemented by checking folder name.
static bool folder_name_is_layout_root(const char *name) {
    return is_layer_dir(name) || is_hex16(name) || strcasecmp(name, "atmosphere") == 0 ||
           strcasecmp(name, "kaihen") == 0 || strcasecmp(name, "contents") == 0 ||
           strcasecmp(name, "nx2-flow") == 0;
}

typedef struct {
    Analyze *a;
    const char *prefix;
} PrefixCtx;

static int analyze_visit_prefixed(void *vctx, const char *rel, const char *full, uint64_t size, bool is_dir) {
    (void)full;
    PrefixCtx *pc = (PrefixCtx *)vctx;
    pc->a->m->size += size;
    char *tmp = (char *)malloc(PATHCAP);
    if (!tmp) return -1;
    snprintf(tmp, PATHCAP, "%s/%s", pc->prefix, rel);
    analyze_entry(pc->a, tmp, size, is_dir);
    free(tmp);
    return 0;
}

static void analyze_folder(OvStagedMod *m) {
    if (!folder_name_is_layout_root(m->name)) { analyze_mod(m); return; }
    Analyze a;
    memset(&a, 0, sizeof(a));
    a.m = m;
    PrefixCtx pc = { &a, m->name };
    Walker w = { analyze_visit_prefixed, &pc, 0 };
    walk_dir(&w, m->path, "", 0);
    analyze_finish(&a);
}

static void match_home(OvStagedMod *m, const OvModHomeTitle *home, int n) {
    m->game_name[0] = 0;
    if (!m->tid_known || !home) return;
    uint64_t tid = strtoull(m->tid_hex, NULL, 16);
    for (int i = 0; i < n; i++) {
        if (home[i].tid == tid) {
            snprintf(m->game_name, sizeof(m->game_name), "%.127s", home[i].name);
            return;
        }
    }
}

void ov_modinst_scan(OvModInstallState *st, const OvModHomeTitle *home, int home_count) {
    if (!st) return;
    int prev_view = st->subview;
    memset(st, 0, sizeof(*st));
    st->subview = prev_view;
    st->scanned = true;

    // Make sure the USB-C drop folder exists (inside the project_spider safe zone).
    if (ov_can_write_in_dir(g_stage[0]) || strncmp(g_stage[0], "user:/", 6) != 0) mkdir_p(g_stage[0]);
    mkdir_p(g_stage[1]);

    for (int s = 0; s < OV_MOD_STAGE_DIRS && st->count < OV_MAX_STAGED_MODS; s++) {
        DIR *d = opendir(g_stage[s]);
        if (!d) continue;
        struct dirent *de;
        while ((de = readdir(d)) != NULL && st->count < OV_MAX_STAGED_MODS) {
            if (de->d_name[0] == '.') continue;
            OvStagedMod *m = &st->items[st->count];
            memset(m, 0, sizeof(*m));
            snprintf(m->path, sizeof(m->path), "%s/%s", g_stage[s], de->d_name);
            struct stat sb;
            if (stat(m->path, &sb) != 0) continue;
            snprintf(m->name, sizeof(m->name), "%.127s", de->d_name);
            snprintf(m->src_label, sizeof(m->src_label), "%s", g_stage_label[s]);
            if (S_ISDIR(sb.st_mode)) {
                m->is_zip = false;
                analyze_folder(m);
            } else if (S_ISREG(sb.st_mode) && ends_with_ci(de->d_name, ".zip")) {
                m->is_zip = true;
                analyze_mod(m);
            } else {
                continue;
            }
            match_home(m, home, home_count);
            st->count++;
        }
        closedir(d);
    }
}

// ---------------------------------------------------------------- manifest
static void safe_name(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && o + 1 < cap; p++) {
        if (ends_with_ci(in, ".zip") && p == (const unsigned char *)in + strlen(in) - 4) break;
        unsigned char c = *p;
        if (isalnum(c) || c == '-' || c == '_' || c >= 0x80) out[o++] = (char)c;
        else out[o++] = '_';
    }
    if (o == 0) out[o++] = 'm';
    out[o] = 0;
}

static bool manifest_path_for(const char *tid, const char *modname, char *out, size_t cap, bool unique) {
    char sn[140];
    safe_name(modname, sn, sizeof(sn));
    mkdir_p(g_manifests);
    for (int i = 0; i < 100; i++) {
        if (i == 0) snprintf(out, cap, "%s/%s_%s.txt", g_manifests, tid, sn);
        else snprintf(out, cap, "%s/%s_%s_%d.txt", g_manifests, tid, sn, i);
        if (!unique || !path_exists(out)) return true;
    }
    return false;
}

// Map logical rel (romfs/..) to actual location honouring disabled state.
static void actual_rel(const char *tiddir, const char *rel, char *out, size_t cap, bool for_write) {
    char on[PATHCAP], off[PATHCAP];
    const char *layer = NULL, *dis = NULL;
    if (strncasecmp(rel, "romfs", 5) == 0 && (rel[5] == 0 || rel[5] == '/')) { layer = "romfs"; dis = "romfs.disabled"; }
    else if (strncasecmp(rel, "exefs", 5) == 0 && (rel[5] == 0 || rel[5] == '/')) { layer = "exefs"; dis = "exefs.disabled"; }
    if (layer) {
        snprintf(on, sizeof(on), "%s/%s", tiddir, layer);
        snprintf(off, sizeof(off), "%s/%s", tiddir, dis);
        if (!dir_exists(on) && dir_exists(off)) {
            snprintf(out, cap, "%s%s", dis, rel + 5);
            return;
        }
        if (!for_write) {
            // uninstall: prefer whichever exists for this file
            char cand[PATHCAP];
            snprintf(cand, sizeof(cand), "%s/%s", tiddir, rel);
            if (!path_exists(cand)) {
                snprintf(cand, sizeof(cand), "%s/%s%s", tiddir, dis, rel + 5);
                if (path_exists(cand)) { snprintf(out, cap, "%s%s", dis, rel + 5); return; }
            }
        }
    }
    snprintf(out, cap, "%s", rel);
}

// ---------------------------------------------------------------- install
typedef struct {
    const OvStagedMod *m;
    const char *pick_tid;     // used for raw entries
    char only_tid[20];        // single TID if known
    FILE *manifests[8];
    char manifest_tids[8][20];
    char manifest_paths[8][PATHCAP];
    int  manifest_n;
    int  installed, skipped, failed;
    Prog *prog;
    uint8_t *buf;
    uint8_t *buf2;
    size_t bufsz;
    char err[200];
    // raw files with TID present? decided in pass
    bool attach_raw_to_tid;
    bool force_tid;
} InstallCtx;


// Use the on-disk spelling of contents/<TID> if it already exists (kaiHEN/SeedSwap may have
// created it in either case); otherwise use the uppercase form used by ov_kaihen.c display.
static void tid_dir_for(const char *tid_upper, char *out, size_t cap) {
    snprintf(out, cap, "%s/%s", g_contents, tid_upper);
    if (dir_exists(out)) return;
    DIR *d = opendir(g_contents);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcasecmp(de->d_name, tid_upper) == 0) {
            char cand[PATHCAP];
            snprintf(cand, sizeof(cand), "%s/%s", g_contents, de->d_name);
            if (dir_exists(cand)) { snprintf(out, cap, "%s", cand); break; }
        }
    }
    closedir(d);
}

static FILE *manifest_for(InstallCtx *ic, const char *tid) {
    for (int i = 0; i < ic->manifest_n; i++)
        if (strcmp(ic->manifest_tids[i], tid) == 0) return ic->manifests[i];
    if (ic->manifest_n >= 8) return NULL;
    char path[PATHCAP];
    if (!manifest_path_for(tid, ic->m->name, path, sizeof(path), true)) return NULL;
    FILE *f = fopen(path, "wb");
    if (!f) return NULL;
    fprintf(f, "OVMODv1\ntid=%s\nname=%s\nsource=%s\n", tid, ic->m->name, ic->m->path);
    int i = ic->manifest_n++;
    ic->manifests[i] = f;
    snprintf(ic->manifest_tids[i], 20, "%s", tid);
    snprintf(ic->manifest_paths[i], PATHCAP, "%s", path);
    return f;
}

// Resolve target for an entry. Returns false if skip.
static bool resolve_target(InstallCtx *ic, const char *entry, char *tid_out, char *dst, size_t dstcap, char *logical, size_t logcap) {
    OvModPathInfo pi;
    bool ok = ov_modinst_classify(entry, &pi);
    if (pi.unsafe) {
        ic->skipped++;
        app_log("Mod install: rejected unsafe path '%s'", entry);
        return false;
    }
    if (!ok) return false;
    if (pi.protected_ss) {
        ic->skipped++;
        app_log("Mod install: skipped SeedSwap-protected entry '%s'", entry);
        return false;
    }
    const char *tid = NULL;
    if (ic->force_tid && ic->pick_tid && is_hex16(ic->pick_tid)) tid = ic->pick_tid;
    else if (pi.has_tid) tid = pi.tid_hex;
    else if (ic->attach_raw_to_tid && ic->only_tid[0]) tid = ic->only_tid;
    else tid = ic->pick_tid;
    if (!tid || !is_hex16(tid)) { ic->skipped++; return false; }
    upper16(tid, tid_out);
    char tiddir[PATHCAP];
    tid_dir_for(tid_out, tiddir, sizeof(tiddir));
    char act[600];
    actual_rel(tiddir, pi.rel, act, sizeof(act), true);
    snprintf(dst, dstcap, "%s/%s", tiddir, act);
    snprintf(logical, logcap, "%s", pi.rel);
    if (ov_path_has_traversal(dst)) { ic->skipped++; return false; }
    return true;
}

static void record_manifest(InstallCtx *ic, const char *tid, const char *logical) {
    FILE *f = manifest_for(ic, tid);
    if (f) { fprintf(f, "file=%s\n", logical); fflush(f); }
}

static int copy_stream(int in, int out, Prog *p, uint8_t *buf, size_t bufsz) {
    for (;;) {
        ssize_t got = read(in, buf, bufsz);
        if (got < 0) { if (errno == EINTR) continue; return -1; }
        if (got == 0) break;
        if (!fd_write_all(out, buf, (size_t)got)) return -3;
        if (!prog_pump(p, (uint64_t)got, false)) return -4;
    }
    return 0;
}

typedef struct {
    InstallCtx *ic;
    const char *root;
    const char *prefix; // optional folder-name prefix
} CopyCtx;

static int install_visit(void *vctx, const char *rel, const char *full, uint64_t size, bool is_dir) {
    CopyCtx *cc = (CopyCtx *)vctx;
    InstallCtx *ic = cc->ic;
    char *entry = (char *)malloc(PATHCAP);
    if (!entry) return -1;
    if (cc->prefix) snprintf(entry, PATHCAP, "%s/%s", cc->prefix, rel);
    else snprintf(entry, PATHCAP, "%s", rel);
    if (is_dir) { free(entry); return 0; }
    char tid[20], *dst = (char *)malloc(PATHCAP), *logical = (char *)malloc(PATHCAP);
    int rc = 0;
    if (dst && logical && resolve_target(ic, entry, tid, dst, PATHCAP * 2, logical, PATHCAP)) {
        ic->prog->cur = logical;
        if (!mkdir_parent(dst)) { ic->failed++; snprintf(ic->err, sizeof(ic->err), "Cannot create folder for %s", logical); }
        else {
            int in = open(full, O_RDONLY);
            int out = in >= 0 ? open_output(dst, size) : -1;
            int r = (in >= 0 && out >= 0) ? copy_stream(in, out, ic->prog, ic->buf, ic->bufsz) : -1;
            if (in >= 0) close(in);
            if (out >= 0 && close(out) != 0 && r == 0) r = -3;
            if (r == 0) {
                record_manifest(ic, tid, logical);
                ic->installed++;
            } else {
                unlink(dst);
                if (r == -4) rc = -4;
                else {
                    ic->failed++;
                    snprintf(ic->err, sizeof(ic->err), "%s while writing %s", r == -3 ? "Write error (SD full?)" : "Read error", logical);
                    if (r == -3) rc = -3;
                }
            }
        }
        ic->prog->files_done++;
        prog_pump(ic->prog, 0, false);
    }
    free(entry); free(dst); free(logical);
    return rc;
}

static uint64_t sd_free_bytes(bool *known) {
    *known = false;
#ifdef __SWITCH__
    FsFileSystem *sfs = fsdevGetDeviceFileSystem("sdmc");
    s64 fr = 0;
    if (sfs && R_SUCCEEDED(fsFsGetFreeSpace(sfs, "/", &fr))) { *known = true; return (uint64_t)fr; }
#endif
    return 0;
}

bool ov_modinst_install(const OvStagedMod *m, const char *tid_hex, uint64_t sd_free, bool sd_free_known,
                        OvModProgressFn cb, void *ctx, char *msg, size_t msgn) {
    if (!m || !m->valid) { snprintf(msg, msgn, "This entry is not a recognised LayeredFS mod."); return false; }
    if (m->needs_game_pick && (!tid_hex || !is_hex16(tid_hex))) {
        snprintf(msg, msgn, "No Title ID in this mod - pick a HOME game first.");
        return false;
    }
    if (!sd_free_known) sd_free = sd_free_bytes(&sd_free_known);
    if (sd_free_known && m->unpacked + (8u << 20) > sd_free) {
        snprintf(msg, msgn, "Not enough SD space: mod needs %.1f MB, SD has %.1f MB free.",
                 m->unpacked / 1048576.0, sd_free / 1048576.0);
        return false;
    }

    InstallCtx *icp = (InstallCtx *)calloc(1, sizeof(InstallCtx));
    if (!icp) { snprintf(msg, msgn, "Out of memory."); return false; }
    InstallCtx *ic = icp;
    ic->m = m;
    ic->pick_tid = tid_hex;
    if (m->tid_known && !m->multi_tid) {
        snprintf(ic->only_tid, sizeof(ic->only_tid), "%s", m->tid_hex);
        ic->attach_raw_to_tid = true;
    }
    // User explicitly chose a different HOME game than the detected Title ID -> redirect everything.
    if (m->tid_known && tid_hex && is_hex16(tid_hex) && strcasecmp(tid_hex, m->tid_hex) != 0) ic->force_tid = true;
    Prog prog;
    memset(&prog, 0, sizeof(prog));
    prog.cb = cb; prog.ctx = ctx; prog.total = m->unpacked; prog.files_total = m->files;
    ic->prog = &prog;
    dir_cache_reset();
    {
        static const size_t sizes[] = { IOBUF_BIG, IOBUF_MID, IOBUF_SMALL };
        ic->bufsz = 0;
        for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]) && !ic->bufsz; i++) {
            ic->buf = (uint8_t *)malloc(sizes[i]);
            ic->buf2 = ic->buf ? (uint8_t *)malloc(sizes[i]) : NULL;
            if (ic->buf && ic->buf2) ic->bufsz = sizes[i];
            else { free(ic->buf); free(ic->buf2); ic->buf = ic->buf2 = NULL; }
        }
    }
    if (!ic->buf || !ic->buf2) { free(ic->buf); free(ic->buf2); free(icp); snprintf(msg, msgn, "Out of memory."); return false; }

    mkdir_p(g_contents);
    bool aborted = false;
    if (m->is_zip) {
        ZipReader z;
        if (!zip_open(&z, m->path)) {
            free(ic->buf); free(ic->buf2); free(icp);
            snprintf(msg, msgn, "Cannot open ZIP %s", m->name);
            return false;
        }
        ZipEntry *en = (ZipEntry *)malloc(sizeof(ZipEntry));
        int r;
        while (en && (r = zip_next(&z, en)) == 1) {
            if (en->is_dir) continue;
            char tid[20];
            char *dst = (char *)malloc(PATHCAP * 2), *logical = (char *)malloc(PATHCAP);
            if (dst && logical && resolve_target(ic, en->name, tid, dst, PATHCAP * 2, logical, PATHCAP)) {
                prog.cur = logical;
                int xr = -1;
                if (!mkdir_parent(dst)) {
                    ic->failed++;
                    snprintf(ic->err, sizeof(ic->err), "Cannot create folder for %s", logical);
                } else {
                    int out = open_output(dst, en->usize);
                    xr = out >= 0 ? zip_extract_data(&z, en, out, &prog, ic->buf, ic->bufsz, ic->buf2, ic->bufsz) : -3;
                    if (out >= 0 && close(out) != 0 && xr == 0) xr = -3;
                    if (xr == 0) {
                        record_manifest(ic, tid, logical);
                        ic->installed++;
                    } else {
                        unlink(dst);
                        if (xr == -4) aborted = true;
                        else {
                            ic->failed++;
                            const char *why = xr == -2 ? "Encrypted ZIP entry" : xr == -3 ? "Write error (SD full?)" :
                                              xr == -5 ? "Unsupported ZIP compression" : xr == -6 ? "CRC mismatch (corrupt ZIP)" : "ZIP read error";
                            snprintf(ic->err, sizeof(ic->err), "%s: %s", why, logical);
                            if (xr == -3) aborted = true;
                        }
                    }
                }
                prog.files_done++;
                prog_pump(&prog, 0, false);
            }
            free(dst); free(logical);
            if (aborted) break;
        }
        free(en);
        zip_close(&z);
    } else {
        CopyCtx cc = { ic, m->path, folder_name_is_layout_root(m->name) ? m->name : NULL };
        Walker w = { install_visit, &cc, 0 };
        int r = walk_dir(&w, m->path, "", 0);
        if (r == -4 || r == -3) aborted = true;
    }
    if (!prog.cancelled) prog_pump(&prog, 0, true);
    for (int i = 0; i < ic->manifest_n; i++) fclose(ic->manifests[i]);
    free(ic->buf); free(ic->buf2);

    if (prog.cancelled) {
        snprintf(msg, msgn, "Install cancelled after %d file(s). Use Uninstall to remove partial files.", ic->installed);
        free(icp);
        return false;
    }
    if (ic->installed == 0) {
        snprintf(msg, msgn, "Nothing installed. %s", ic->err[0] ? ic->err : "No deployable files.");
        free(icp);
        return false;
    }
    if (ic->failed) {
        snprintf(msg, msgn, "Installed %d file(s), %d failed: %s", ic->installed, ic->failed, ic->err);
        free(icp);
        return false;
    }
    snprintf(msg, msgn, "Installed '%s': %d file(s)%s%s. Relaunch the game to apply.",
             m->name, ic->installed, ic->skipped ? ", skipped " : "", ic->skipped ? "unsafe/SeedSwap entries" : "");
    app_log("Mod install: %s", msg);
    free(icp);
    return true;
}

// ---------------------------------------------------------------- uninstall
static int manifest_belongs(const char *fname, const char *tid) {
    return strncasecmp(fname, tid, 16) == 0 && fname[16] == '_' && ends_with_ci(fname, ".txt");
}

int ov_modinst_manifest_count(const char *tid_hex) {
    if (!tid_hex || !is_hex16(tid_hex)) return 0;
    DIR *d = opendir(g_manifests);
    if (!d) return 0;
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) if (manifest_belongs(de->d_name, tid_hex)) n++;
    closedir(d);
    return n;
}

static void prune_empty(const char *tiddir, const char *rel) {
    char *p = (char *)malloc(PATHCAP);
    if (!p) return;
    snprintf(p, PATHCAP, "%s", rel);
    for (;;) {
        char *slash = strrchr(p, '/');
        if (!slash) break;
        *slash = 0;
        char *full = (char *)malloc(PATHCAP * 2);
        if (!full) break;
        snprintf(full, PATHCAP * 2, "%s/%s", tiddir, p);
        int pr = rmdir(full);
        free(full);
        if (pr != 0) break; // not empty or missing
    }
    free(p);
}

static bool safe_manifest_rel(const char *rel) {
    if (!rel[0] || rel[0] == '/' || ov_path_has_traversal(rel)) return false;
    OvModPathInfo pi;
    // manifest stores logical rel like romfs/...; classify as raw
    if (!ov_modinst_classify(rel, &pi)) return false;
    if (pi.has_tid) return false;
    return true;
}

bool ov_modinst_uninstall_tid(const char *tid_hex, char *msg, size_t msgn) {
    if (!tid_hex || !is_hex16(tid_hex)) { snprintf(msg, msgn, "Invalid Title ID."); return false; }
    char tid[20];
    upper16(tid_hex, tid);
    DIR *d = opendir(g_manifests);
    if (!d) { snprintf(msg, msgn, "No OunceVault install record for %s (mod was not installed by OunceVault).", tid); return false; }
    char tiddir[PATHCAP];
    tid_dir_for(tid, tiddir, sizeof(tiddir));
    int deleted = 0, mods = 0, skipped = 0;
    struct dirent *de;
    char (*list)[256] = calloc(64, 256);
    int ln = 0;
    if (!list) { closedir(d); snprintf(msg, msgn, "Out of memory."); return false; }
    while ((de = readdir(d)) != NULL && ln < 64) {
        if (manifest_belongs(de->d_name, tid)) snprintf(list[ln++], 256, "%s", de->d_name);
    }
    closedir(d);
    for (int i = 0; i < ln; i++) {
        char mp[PATHCAP];
        snprintf(mp, sizeof(mp), "%s/%s", g_manifests, list[i]);
        FILE *f = fopen(mp, "rb");
        if (!f) continue;
        mods++;
        char *line = (char *)malloc(PATHCAP);
        if (!line) { fclose(f); break; }
        while (fgets(line, PATHCAP, f)) {
            size_t l = strlen(line);
            while (l && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0;
            if (strncmp(line, "file=", 5) != 0) continue;
            const char *rel = line + 5;
            if (!safe_manifest_rel(rel)) { skipped++; continue; }
            if (ov_modinst_is_seedswap_protected(rel)) {
                skipped++;
                app_log("Mod uninstall: refused SeedSwap-protected '%s'", rel);
                continue;
            }
            char act[600];
            actual_rel(tiddir, rel, act, sizeof(act), false);
            char *full = (char *)malloc(PATHCAP * 2);
            if (!full) break;
            snprintf(full, PATHCAP * 2, "%s/%s", tiddir, act);
            struct stat sb;
            int st_ok = stat(full, &sb);
            int is_reg = st_ok == 0 && S_ISREG(sb.st_mode);
            int un = is_reg ? unlink(full) : -1;
            free(full);
            if (st_ok != 0 || !is_reg) continue;
            if (un == 0) { deleted++; prune_empty(tiddir, act); }
        }
        free(line);
        fclose(f);
        unlink(mp);
    }
    free(list);
    if (mods == 0) {
        snprintf(msg, msgn, "No OunceVault install record for %s (mod was not installed by OunceVault).", tid);
        return false;
    }
    snprintf(msg, msgn, "Uninstalled %d mod(s) for %s: %d file(s) removed%s. SeedSwap and other files untouched.",
             mods, tid, deleted, skipped ? " (protected entries skipped)" : "");
    app_log("Mod uninstall: %s", msg);
    return true;
}

// ---------------------------------------------------------------- delete source
static int rm_rf(const char *path, int depth) {
    if (depth > 40) return -1;
    struct stat sb;
    if (stat(path, &sb) != 0) return 0;
    if (!S_ISDIR(sb.st_mode)) return unlink(path);
    DIR *d = opendir(path);
    if (!d) return -1;
    struct dirent *de;
    int rc = 0;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char *child = (char *)malloc(PATHCAP);
        if (!child) { rc = -1; break; }
        snprintf(child, PATHCAP, "%s/%s", path, de->d_name);
        if (rm_rf(child, depth + 1) != 0) rc = -1;
        free(child);
    }
    closedir(d);
    if (rmdir(path) != 0) rc = -1;
    return rc;
}

bool ov_modinst_delete_source(const OvStagedMod *m, char *msg, size_t msgn) {
    if (!m) return false;
    bool inside = false;
    for (int s = 0; s < OV_MOD_STAGE_DIRS; s++) {
        size_t n = strlen(g_stage[s]);
        if (strncmp(m->path, g_stage[s], n) == 0 && m->path[n] == '/' && m->path[n + 1] && !strchr(m->path + n + 1, '/'))
            inside = true;
    }
    if (!inside || ov_path_has_traversal(m->path)) {
        snprintf(msg, msgn, "Refusing to delete: source is not directly inside a mods drop folder.");
        return false;
    }
    if (strncmp(m->path, "user:/", 6) == 0 && !ov_can_delete_path(m->path)) {
        snprintf(msg, msgn, "Refusing to delete outside user:/project_spider/.");
        return false;
    }
    if (rm_rf(m->path, 0) != 0) {
        snprintf(msg, msgn, "Could not fully delete %s", m->name);
        return false;
    }
    snprintf(msg, msgn, "Deleted source '%s'.", m->name);
    return true;
}
